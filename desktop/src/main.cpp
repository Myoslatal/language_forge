#include <SDL.h>
#include <SDL_image.h>
#include <SDL_ttf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <ctime>
#include <cstdarg>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"
#include "miniz.h"
#include "model.h"
#include "vocabulary.h"
#include "images.h"
#include "lexicon.h"
#include "audio.h"
#include "pos.h"
#include "resource_scope.h"
#include "tts.h"
#include "rich_text.h"
#include <SDL_mixer.h>
#include "nlohmann/json.hpp"

namespace {

using namespace forge;

static inline ImVec2 operator+(const ImVec2& a, const ImVec2& b) {
  return ImVec2(a.x + b.x, a.y + b.y);
}


using json = nlohmann::json;

constexpr int kWindowWidth = 1280;
constexpr int kWindowHeight = 860;

ImVec4 color(int r, int g, int b, int a = 255) {
  return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
}

std::string fmt(const char* format, ...) {
  char buffer[1024];
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  return buffer;
}

std::string trimCopy(std::string value) {
  auto notSpace = [](unsigned char c) { return !std::isspace(c); };
  value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
  value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
  return value;
}

std::string formatDuration(int millis) {
  if (millis < 0) millis = 0;
  const int totalSeconds = millis / 1000;
  const int minutes = totalSeconds / 60;
  const int seconds = totalSeconds % 60;
  return fmt("%d:%02d", minutes, seconds);
}

ImFont* addFontFromPath(const fs::path& path, float size, ImFontConfig* config,
                         const ImWchar* ranges) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return nullptr;
  const std::streamsize length = input.tellg();
  if (length <= 0) return nullptr;
  input.seekg(0, std::ios::beg);
  void* data = ImGui::MemAlloc(static_cast<std::size_t>(length));
  if (!data) return nullptr;
  if (!input.read(static_cast<char*>(data), length)) {
    ImGui::MemFree(data);
    return nullptr;
  }
  return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
      data, static_cast<int>(length), size, config, ranges);
}

void addLatinFallback(float size) {
  static const ImWchar ranges[] = {0x0100, 0x02FF, 0};
  std::vector<std::string> candidates = {
      "/usr/share/fonts/noto/NotoSans-Regular.ttf",
      "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "C:/Windows/Fonts/segoeui.ttf",
      "C:/Windows/Fonts/arial.ttf",
      "C:/Windows/Fonts/calibri.ttf",
  };
  for (const auto& candidate : candidates) {
    std::error_code ec;
    const fs::path path = pathFromUtf8(candidate);
    if (!fs::exists(path, ec)) continue;
    ImFontConfig config;
    config.MergeMode = true;
    config.FontNo = 0;
    config.OversampleH = 2;
    config.OversampleV = 2;
    config.PixelSnapH = true;
    if (addFontFromPath(path, size, &config, ranges)) return;
  }
}

std::string formatTime(std::int64_t millis) {
  if (millis <= 0) return "—";
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
  const std::int64_t diff = now - millis;
  if (diff < 60000) return "刚刚";
  if (diff < 3600000) return fmt("%lld 分钟前", static_cast<long long>(diff / 60000));
  if (diff < 86400000) return fmt("%lld 小时前", static_cast<long long>(diff / 3600000));
  if (diff < 604800000) return fmt("%lld 天前", static_cast<long long>(diff / 86400000));
  std::time_t time = static_cast<std::time_t>(millis / 1000);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &time);
#else
  localtime_r(&time, &tm);
#endif
  char out[32];
  std::strftime(out, sizeof(out), "%Y-%m-%d", &tm);
  return out;
}

bool endsWithConlang(const fs::path& path) {
  std::string ext = utf8(path.extension());
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext == ".conlang";
}

struct BrowserEntry {
  std::string name;
  bool directory = false;
};

struct DrawStroke {
  std::vector<ImVec2> points;
  bool eraser = false;
  float width = 8.0f;
};

struct DrawCanvas {
  int width = 300;
  int height = 200;
  std::vector<DrawStroke> strokes;
  std::vector<DrawStroke> redo;
  SDL_Surface* surface = nullptr;
  SDL_Texture* texture = nullptr;
  DrawStroke active;
  bool drawing = false;
};

void canvasSetPixel(SDL_Surface* surface, int x, int y, Uint32 color, bool erase) {
  if (!surface || x < 0 || y < 0 || x >= surface->w || y >= surface->h) return;
  Uint32* pixels = static_cast<Uint32*>(surface->pixels);
  const int index = y * (surface->pitch / 4) + x;
  if (erase) pixels[index] = 0;
  else pixels[index] = color;
}

void canvasDot(SDL_Surface* surface, float x, float y, float radius, bool erase) {
  const int minX = static_cast<int>(std::floor(x - radius));
  const int maxX = static_cast<int>(std::ceil(x + radius));
  const int minY = static_cast<int>(std::floor(y - radius));
  const int maxY = static_cast<int>(std::ceil(y + radius));
  for (int py = minY; py <= maxY; ++py) {
    for (int px = minX; px <= maxX; ++px) {
      const float dx = px - x;
      const float dy = py - y;
      if (dx * dx + dy * dy <= radius * radius) canvasSetPixel(surface, px, py, 0xFF000000, erase);
    }
  }
}

void canvasLine(SDL_Surface* surface, ImVec2 a, ImVec2 b, float width, bool erase) {
  const float length = std::max(std::abs(b.x - a.x), std::abs(b.y - a.y));
  const int steps = std::max(1, static_cast<int>(length));
  for (int i = 0; i <= steps; ++i) {
    const float t = static_cast<float>(i) / steps;
    canvasDot(surface, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
              std::max(1.0f, width * 0.5f), erase);
  }
}

void canvasClear(DrawCanvas& canvas) {
  if (!canvas.surface) return;
  SDL_FillRect(canvas.surface, nullptr, SDL_MapRGBA(canvas.surface->format, 0, 0, 0, 0));
  if (canvas.texture) {
    SDL_DestroyTexture(canvas.texture);
    canvas.texture = nullptr;
  }
}

void canvasReplay(DrawCanvas& canvas) {
  canvasClear(canvas);
  for (const auto& stroke : canvas.strokes) {
    if (stroke.points.empty()) continue;
    if (stroke.points.size() == 1) {
      canvasDot(canvas.surface, stroke.points[0].x, stroke.points[0].y,
                std::max(1.0f, stroke.width * 0.5f), stroke.eraser);
    } else {
      for (std::size_t i = 1; i < stroke.points.size(); ++i) {
        canvasLine(canvas.surface, stroke.points[i - 1], stroke.points[i], stroke.width,
                   stroke.eraser);
      }
    }
  }
  if (canvas.texture) {
    SDL_DestroyTexture(canvas.texture);
    canvas.texture = nullptr;
  }
}

bool canvasSavePng(DrawCanvas& canvas, const fs::path& path) {
  if (!canvas.surface) return false;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  return IMG_SavePNG(canvas.surface, utf8(path).c_str()) == 0;
}

void canvasUndo(DrawCanvas& canvas) {
  if (canvas.strokes.empty()) return;
  canvas.redo.push_back(canvas.strokes.back());
  canvas.strokes.pop_back();
  canvasReplay(canvas);
}

void canvasRedo(DrawCanvas& canvas) {
  if (canvas.redo.empty()) return;
  canvas.strokes.push_back(canvas.redo.back());
  canvas.redo.pop_back();
  canvasReplay(canvas);
}

SDL_Texture* textureForImage(SDL_Renderer* renderer, const fs::path& path,
                             std::map<std::string, SDL_Texture*>& cache) {
  if (path.empty() || !fs::exists(path)) return nullptr;
  const std::string key = utf8(path);
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  SDL_Surface* surface = IMG_Load(key.c_str());
  if (!surface) return nullptr;
  SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
  SDL_FreeSurface(surface);
  if (texture) cache[key] = texture;
  return texture;
}

void writeLe16(std::ofstream& out, Uint16 value) {
  const char bytes[2] = {static_cast<char>(value & 0xFF),
                         static_cast<char>((value >> 8) & 0xFF)};
  out.write(bytes, 2);
}

void writeLe32(std::ofstream& out, Uint32 value) {
  const char bytes[4] = {static_cast<char>(value & 0xFF),
                         static_cast<char>((value >> 8) & 0xFF),
                         static_cast<char>((value >> 16) & 0xFF),
                         static_cast<char>((value >> 24) & 0xFF)};
  out.write(bytes, 4);
}

bool writeWavFile(const fs::path& path, const std::vector<Uint8>& pcm, int frequency,
                  int channels) {
  if (pcm.empty() || frequency <= 0 || channels <= 0) return false;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  const Uint32 dataSize = static_cast<Uint32>(pcm.size());
  const Uint32 byteRate = static_cast<Uint32>(frequency * channels * 2);
  out.write("RIFF", 4);
  writeLe32(out, 36 + dataSize);
  out.write("WAVE", 4);
  out.write("fmt ", 4);
  writeLe32(out, 16);
  writeLe16(out, 1);
  writeLe16(out, static_cast<Uint16>(channels));
  writeLe32(out, static_cast<Uint32>(frequency));
  writeLe32(out, byteRate);
  writeLe16(out, static_cast<Uint16>(channels * 2));
  writeLe16(out, 16);
  out.write("data", 4);
  writeLe32(out, dataSize);
  out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(pcm.size()));
  return static_cast<bool>(out);
}

std::vector<Uint8>* gRecordBuffer = nullptr;

void SDLCALL recordCallback(void*, Uint8* stream, int length) {
  if (!gRecordBuffer || length <= 0) return;
  gRecordBuffer->insert(gRecordBuffer->end(), stream, stream + length);
}

static int clozeBlankCount(const std::string& text);
static std::vector<std::string> clozeSplit(const std::string& text);

static bool drawAutoMultiline(const char* id, char* buffer, std::size_t size,
                              int minLines = 1) {
  if (!buffer || size == 0) return false;
  const std::string value(buffer);
  int lines = std::max(1, minLines);
  std::size_t start = 0;
  const float width = std::max(120.0f, ImGui::GetContentRegionAvail().x - 18.0f);
  while (start <= value.size()) {
    const std::size_t newline = value.find('\n', start);
    const std::string line = value.substr(start, newline == std::string::npos
        ? std::string::npos : newline - start);
    const float textWidth = ImGui::CalcTextSize(line.c_str()).x;
    lines += static_cast<int>(std::max(0.0f, textWidth - 1.0f) / width);
    if (newline == std::string::npos) break;
    start = newline + 1;
  }
  const float height = ImGui::GetTextLineHeightWithSpacing() * std::max(1, lines)
      + ImGui::GetStyle().FramePadding.y * 2.0f;
  return ImGui::InputTextMultiline(id, buffer, size, ImVec2(-1, height),
                                   ImGuiInputTextFlags_NoHorizontalScroll);
}

static bool drawRichAutoMultiline(const char* id, char* buffer, std::size_t size,
                                  int minLines = 1, float fixedWidth = -1.0f) {
  if (!buffer || size == 0) return false;
  const std::string value(buffer);
  int lines = std::max(1, minLines);
  std::size_t start = 0;
  const float width = fixedWidth > 0.0f ? fixedWidth
      : std::max(120.0f, ImGui::GetContentRegionAvail().x - 18.0f);
  while (start <= value.size()) {
    const std::size_t newline = value.find('\n', start);
    const std::string line = value.substr(start, newline == std::string::npos
        ? std::string::npos : newline - start);
    const float textWidth = ImGui::CalcTextSize(line.c_str()).x;
    lines += static_cast<int>(std::max(0.0f, textWidth - 1.0f) / width);
    if (newline == std::string::npos) break;
    start = newline + 1;
  }
  const float height = ImGui::GetTextLineHeightWithSpacing() * std::max(1, lines)
      + ImGui::GetStyle().FramePadding.y * 2.0f;
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
  const bool changed = ImGui::InputTextMultiline(
      id, buffer, size, ImVec2(fixedWidth > 0.0f ? fixedWidth : -1.0f, height),
      ImGuiInputTextFlags_NoHorizontalScroll);
  ImGui::PopStyleColor();

  const ImVec2 fieldMin = ImGui::GetItemRectMin();
  const ImVec2 fieldMax = ImGui::GetItemRectMax();
  const ImVec2 pad = ImGui::GetStyle().FramePadding;
  const float maxX = fieldMax.x - pad.x;
  const float lineH = ImGui::GetTextLineHeight();
  const ImU32 normal = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 accent = IM_COL32(47, 111, 235, 255);
  const std::string text(buffer);
  std::vector<std::pair<int, int>> tokens;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '#') continue;
    std::size_t open = i + 1;
    while (open < text.size() && std::isspace(static_cast<unsigned char>(text[open]))) ++open;
    if (open >= text.size() || text[open] != '<') continue;
    std::size_t close = text.find('>', open + 1);
    if (close == std::string::npos) break;
    tokens.push_back({static_cast<int>(i), static_cast<int>(close + 1)});
    i = close;
  }
  struct PreviewColor { int start; int end; ImU32 color; };
  std::vector<PreviewColor> colors;
  auto addColor = [&](std::size_t startIndex, std::size_t endIndex) {
    if (endIndex <= startIndex) return;
    const std::string hex = text.substr(startIndex, endIndex - startIndex);
    if (hex.size() != 6 && hex.size() != 8) return;
    unsigned long value = std::strtoul(hex.c_str(), nullptr, 16);
    const ImU32 color = hex.size() == 8
        ? IM_COL32((value >> 16) & 255, (value >> 8) & 255, value & 255, (value >> 24) & 255)
        : IM_COL32((value >> 16) & 255, (value >> 8) & 255, value & 255, 255);
    colors.push_back({static_cast<int>(startIndex), static_cast<int>(endIndex), color});
  };
  const char* prefixes[] = {"#<color#", "#<underline#", "#<block#"};
  for (const char* prefix : prefixes) {
    std::size_t at = 0;
    while ((at = text.find(prefix, at)) != std::string::npos) {
      const std::size_t hexStart = at + std::strlen(prefix);
      const std::size_t hexEnd = text.find('#', hexStart);
      addColor(hexStart, hexEnd);
      if (std::strcmp(prefix, "#<block#") == 0 && hexEnd != std::string::npos) {
        addColor(hexEnd + 1, text.find('#', hexEnd + 1));
      }
      at += std::strlen(prefix);
    }
  }
  ImDrawList* draw = ImGui::GetWindowDrawList();
  std::size_t index = 0;
  float x = fieldMin.x + pad.x;
  float y = fieldMin.y + pad.y;
  while (index < text.size()) {
    unsigned char lead = static_cast<unsigned char>(text[index]);
    std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : 4;
    length = std::min(length, text.size() - index);
    const std::string glyph = text.substr(index, length);
    if (glyph == "\n") { x = fieldMin.x + pad.x; y += lineH; index += length; continue; }
    const float glyphWidth = ImGui::CalcTextSize(glyph.c_str()).x;
    if (x + glyphWidth > maxX && x > fieldMin.x + pad.x) {
      x = fieldMin.x + pad.x;
      y += lineH;
    }
    bool highlighted = false;
    for (const auto& token : tokens) {
      if (static_cast<int>(index) >= token.first && static_cast<int>(index) < token.second) {
        highlighted = true; break;
      }
    }
    draw->AddText(ImVec2(x, y), highlighted ? accent : normal, glyph.c_str());
    for (const auto& color : colors) {
      if (static_cast<int>(index) == color.start) {
        draw->AddLine(ImVec2(x, y + lineH - 1),
            ImVec2(x + glyphWidth * static_cast<float>(color.end - color.start), y + lineH - 1),
            color.color, 1.5f);
        break;
      }
    }
    x += glyphWidth;
    index += length;
  }
  return changed;
}

struct App {
  std::unique_ptr<Store> store;
  SDL_Window* window = nullptr;
  SDL_Renderer* renderer = nullptr;
  ImFont* font = nullptr;
  bool dark = false;
  bool running = true;

  enum class Screen { Home, Structure, Course, Resources, Vocabulary, VocabularyEditor, Fonts, Images, Audios, Pos, QuestionEditor, Learning, VocabHints, Help };
  Screen screen = Screen::Home;
  std::vector<ProjectSummary> projects;
  ProjectSummary project;
  Structure structure;
  std::string folder;
  std::string chapterId;
  std::string unitId;
  std::string courseId;
  std::set<std::string> expanded;

  enum class ModalKind {
    None,
    NewProject,
    AddChapter,
    AddUnit,
    AddCourse,
    AddQuestion,
    RenameChapter,
    RenameUnit,
    RenameCourse,
    ConfirmProject,
    ConfirmChapter,
    ConfirmUnit,
    ConfirmCourse,
    ConfirmQuestion,
    ConfirmVocabulary,
    ConfirmFont,
    ConfirmImage,
    ConfirmAudio,
    ConfirmPos,
    DiscardVocabulary
  };
  ModalKind modal = ModalKind::None;
  std::string modalTitle;
  std::string modalMessage;
  std::string modalId1;
  std::string modalId2;
  std::string modalId3;
  char modalInput[256] = {};
  char projectNameInput[256] = {};
  char projectLineInput[256] = {};

  bool cardDialog = false;
  std::string cardFolder;

  std::unique_ptr<VocabularyStore> vocabulary;
  std::unique_ptr<FontStore> fonts;
  std::unique_ptr<ImageStore> imageStore;
  std::unique_ptr<ImageStore> courseImageStore;
  std::string courseImageId;
  bool courseImageScope = false;
  bool optionImagePickerOpen = false;
  int optionImagePickerIndex = -1;
  bool optionImagePickerListen = false;
  bool optionImagePickerForQuestion = false;
  bool optionImageImportPending = false;
  std::map<std::string, SDL_Texture*> imageTextures;
  std::unique_ptr<AudioStore> audioStore;
  std::unique_ptr<AudioStore> courseAudioStore;
  std::string courseAudioId;
  bool resourceScopeCourse = false;
  bool courseAudioScope = false;
  std::unique_ptr<PosStore> posStore;
  bool posEditorOpen = false;
  std::string posEditId;
  char posNameInput[256] = {};
  char posDescriptionInput[1024] = {};
  char posCodeInput[256] = {};
  char audioSearch[256] = {};
  bool audioCodeOpen = false;
  std::string audioCodeId;
  std::string audioCodeFile;
  char audioCodeInput[256] = {};
  std::string pendingAudioPath;
  std::string originalAudioPath;
  std::string removedAudioPath;
  bool audioPlaying = false;
  std::string playingAudioFile;
  double audioPlayDeadline = 0.0;
  Mix_Music* currentMusic = nullptr;
  bool recording = false;
  SDL_AudioDeviceID recordDevice = 0;
  std::vector<Uint8> recordBuffer;
  double recordStart = 0.0;
  ImFont* vocabFont = nullptr;
  ImFont* richBoldFont = nullptr;
  ImFont* richItalicFont = nullptr;
  std::map<std::string, ImFont*> richFontCache;
  double audioPlayStart = 0.0;
  double audioPlayDuration = 0.0;
  std::string pendingImagePath;
  std::string originalImagePath;
  std::string removedImagePath;
  char imageSearch[256] = {};
  bool imageCodeOpen = false;
  bool imageCodeCourse = false;
  std::string imageCodeId;
  std::string imageCodeFile;
  char imageCodeInput[256] = {};
  bool cropOpen = false;
  fs::path cropSourcePath;
  SDL_Surface* cropSurface = nullptr;
  SDL_Texture* cropTexture = nullptr;
  float cropX = 0.1f;
  float cropY = 0.1f;
  float cropW = 0.8f;
  float cropH = 0.8f;
  bool drawPresetOpen = false;
  int drawPresetWidth = 512;
  int drawPresetHeight = 512;
  bool drawOpen = false;
  bool focusAudioSection = false;
  bool ttsGeneratedAudio = false;
  char ttsTextInput[1024] = {};
  char ttsLangInput[128] = {};
  bool drawEraser = false;
  float drawWidth = 8.0f;
  int cropDragMode = 0;
  DrawCanvas drawCanvas;
  VocabEntry editEntry;
  std::string editId;
  bool editIsNew = false;
  bool editDirty = false;
  bool pickerOpen = false;
  bool pickerForQuestion = false;
  bool pickerForBlocks = false;
  bool pickerForTypePrompt = false;
  bool pickerForListenAudio = false;
  bool pickerForListenOption = false;
  int listenOptionPickIndex = -1;
  bool pickerForChoiceOption = false;
  int choiceOptionPickIndex = -1;
  bool pickerForMatchSide = false;
  int matchPickPair = -1;
  std::string matchPickSide = "l";
  std::string pickerForId;
  std::map<std::string, std::string> tokenTexts;
  std::map<std::string, int> tokenCursors;
  std::map<std::string, std::string> tokenErrors;
  std::string tokenTargetKey;
  std::vector<QuestionOptionItem> sentenceTokenItems;
  char sentenceTokenMirror[4096] = {};
  bool sentenceTouched = false;
  Question editQuestion;
  bool questionIsNew = false;
  bool questionDirty = false;
  char questionOptions[4][256] = {};
  char arrangePromptInput[512] = {};
  char typeAnswersInput[2048] = {};
  char cardWordInput[256] = {};
  char cardPronInput[256] = {};
  char cardDefInput[1024] = {};
  char cardDetailInput[2048] = {};
  char readingPassageInput[4096] = {};
  char explainInput[2048] = {};
  char readingPromptInput[1024] = {};
  int readingMode = 0;
  char clozeTextInput[4096] = {};
  char clozePromptInput[1024] = {};
  char customLabelInput[256] = {};
  char customBodyInput[4096] = {};
  char customPromptInput[1024] = {};
  char clozeOptionsInput[4][256] = {};
  bool clozeChecks[4] = {};
  std::vector<QuestionOptionItem> clozePromptItems;
  std::vector<std::vector<QuestionOptionItem>> clozeCandidateItems;
  bool pickerForClozeWord = false;
  int clozePickIndex = -1;
  bool pickerForCardWord = false;
  std::vector<int> clozeFilled;
  std::string clozeQuestionId;
  bool learningComplete = false;
  bool learningWrongExplain = false;
  std::string explainQuestionId;
  bool learningShowList = false;
  bool learningExitConfirm = false;
  std::set<std::string> unlockedCourseIds;
  std::set<std::string> completedCourseIds;
  struct LearningBest {
    int bestCorrect = 0;
    int bestTotal = 0;
    int bestAccuracy = 0;
    long long updatedAt = 0;
  };
  std::map<std::string, LearningBest> learningBest;
  bool learningStatsLoaded = false;
  std::string learningStatsFolder;
  std::string learningRunCourseId;
  int learningRunEligible = 0;
  int learningRunAnswered = 0;
  int learningRunCorrect = 0;
  bool learningRunQuestionCounted = false;
  std::string learningRunQuestionId;
  bool learningRunBestRefreshed = false;
  bool learningRunFinished = false;
  bool learningScrollTop = false;
  bool learningSelfTest = false;
  bool helpShowTags = false;
  bool questionPreviewMode = false;
  std::string learningModeCourseId;
  bool learningModeDialogPending = false;
  std::map<std::string, std::string> courseVocabHints;
  std::string courseVocabHintsCourseId;
  bool courseVocabHintsLoaded = false;
  bool vocabHintPickerOpen = false;
  bool vocabHintEditorOpen = false;
  bool vocabHintDeleteOpen = false;
  std::string vocabHintEditId;
  std::string vocabHintDeleteId;
  char vocabHintSearch[256] = {};
  char vocabHintEditBody[8192] = {};

  std::vector<Course*> allCoursesFlat() {
    std::vector<Course*> courses;
    for (auto& chapter : structure.chapters)
      for (auto& unit : chapter.units)
        for (auto& course : unit.courses) courses.push_back(&course);
    return courses;
  }

  void loadCourseProgress() {
    unlockedCourseIds.clear();
    completedCourseIds.clear();
    if (folder.empty()) return;
    std::ifstream in(currentProjectDirectory() / "progress.json");
    if (in) {
      try {
        json data;
        in >> data;
        for (const auto& id : data.value("unlockedCourseIds", json::array()))
          if (id.is_string()) unlockedCourseIds.insert(id.get<std::string>());
        for (const auto& id : data.value("completedCourseIds", json::array()))
          if (id.is_string()) completedCourseIds.insert(id.get<std::string>());
      } catch (...) {
        unlockedCourseIds.clear();
        completedCourseIds.clear();
      }
    }
    normalizeCourseProgress();
  }

  void normalizeCourseProgress() {
    auto courses = allCoursesFlat();
    if (!courses.empty()) unlockedCourseIds.insert(courses.front()->id);
    for (std::size_t i = 0; i < courses.size(); ++i) {
      Course* course = courses[i];
      if (completedCourseIds.count(course->id)) unlockedCourseIds.insert(course->id);
      if (i > 0 && completedCourseIds.count(courses[i - 1]->id)) {
        unlockedCourseIds.insert(course->id);
      }
    }
  }

  bool allCoursesCompleted() {
    auto courses = allCoursesFlat();
    if (courses.empty()) return false;
    for (Course* course : courses) {
      if (!completedCourseIds.count(course->id)) return false;
    }
    return true;
  }

  bool saveCourseProgress() {
    if (folder.empty()) return false;
    json data;
    data["version"] = 1;
    data["unlockedCourseIds"] = unlockedCourseIds;
    data["completedCourseIds"] = completedCourseIds;
    fs::path target = currentProjectDirectory() / "progress.json";
    fs::path temp = target;
    temp += ".tmp";
    try {
      std::ofstream out(temp);
      out << data.dump();
      out.close();
      std::error_code ec;
      fs::rename(temp, target, ec);
      return !ec;
    } catch (...) {
      return false;
    }
  }

  void loadLearningStats() {
    learningBest.clear();
    learningStatsLoaded = true;
    learningStatsFolder = folder;
    if (folder.empty()) return;
    std::ifstream in(currentProjectDirectory() / "learning-stats.json");
    if (!in) return;
    try {
      json data;
      in >> data;
      if (data.value("version", 0) != 1 || !data.contains("courses") ||
          !data["courses"].is_object()) {
        return;
      }
      for (auto it = data["courses"].begin(); it != data["courses"].end(); ++it) {
        if (!it.value().is_object()) continue;
        const int total = std::max(0, it.value().value("bestTotal", 0));
        const int correct = std::max(0, it.value().value("bestCorrect", 0));
        if (total <= 0 || correct > total) continue;
        LearningBest best;
        best.bestCorrect = correct;
        best.bestTotal = total;
        best.bestAccuracy = it.value().value("bestAccuracy",
            static_cast<int>(std::lround(correct * 100.0 / total)));
        best.updatedAt = it.value().value("updatedAt", 0LL);
        learningBest[it.key()] = best;
      }
    } catch (...) {
      learningBest.clear();
    }
  }

  void ensureLearningStatsLoaded() {
    if (!learningStatsLoaded || learningStatsFolder != folder) loadLearningStats();
  }

  bool saveLearningStats() {
    if (folder.empty()) return false;
    json courses = json::object();
    for (const auto& item : learningBest) {
      courses[item.first] = json{{"bestCorrect", item.second.bestCorrect},
                                 {"bestTotal", item.second.bestTotal},
                                 {"bestAccuracy", item.second.bestAccuracy},
                                 {"updatedAt", item.second.updatedAt}};
    }
    json data = json{{"version", 1}, {"courses", courses}};
    fs::path target = currentProjectDirectory() / "learning-stats.json";
    fs::path temp = target;
    temp += ".tmp";
    try {
      std::ofstream out(temp);
      out << data.dump();
      out.close();
      std::error_code ec;
      fs::rename(temp, target, ec);
      return !ec;
    } catch (...) {
      return false;
    }
  }

  bool answerableQuestion(const Question& question) const {
    if (question.type == "card") return false;
    if (question.type == "custom") {
      const std::string mode = question.customMode.empty() ? "choice" : question.customMode;
      if (mode == "none") return false;
    }
    return true;
  }

  Question* firstAnswerableQuestion(Course* course) {
    if (!course) return nullptr;
    for (auto& question : course->questions)
      if (answerableQuestion(question)) return &question;
    return nullptr;
  }

  Question* nextAnswerableQuestion(Course* course, Question* current) {
    if (!course || !current) return nullptr;
    bool after = false;
    for (auto& question : course->questions) {
      if (after && answerableQuestion(question)) return &question;
      if (&question == current) after = true;
    }
    return nullptr;
  }

  int answerableQuestionPosition(Course* course, Question* current) {
    if (!course || !current) return 0;
    int position = 0;
    for (auto& question : course->questions) {
      if (!answerableQuestion(question)) continue;
      ++position;
      if (&question == current) return position;
    }
    return 0;
  }

  bool isLastAnswerableQuestion(Course* course, Question* current) {
    return nextAnswerableQuestion(course, current) == nullptr;
  }

  void startLearningCourse(Course* course, bool selfTest) {
    if (!course) return;
    Question* first = nullptr;
    if (selfTest) {
      first = firstAnswerableQuestion(course);
      if (!first) {
        showToast("本课没有可自测的题目");
        return;
      }
    }
    learningSelfTest = selfTest;
    courseId = course->id;
    learningShowList = false;
    learningScrollTop = true;
    learningComplete = false;
    learningAnswered = false;
    learningSelected = -1;
    learningHintId.clear();
    learningWrongExplain = false;
    learningRunFinished = false;
    beginLearningRun(course);
    learningCourseId = course->id;
    if (selfTest) {
      learningQuestionId = first->id;
    } else {
      learningQuestionId = course->questions.empty() ? "" : course->questions.front().id;
    }
  }

  void beginLearningRun(Course* course) {
    learningRunCourseId = course ? course->id : "";
    learningRunEligible = 0;
    learningRunAnswered = 0;
    learningRunCorrect = 0;
    learningRunQuestionCounted = false;
    learningRunQuestionId.clear();
    learningRunBestRefreshed = false;
    learningRunFinished = false;
    if (course) {
      for (const auto& question : course->questions)
        if (answerableQuestion(question)) learningRunEligible++;
    }
  }

  void recordLearningAttempt(bool correct) {
    if (learningRunQuestionCounted || learningQuestionId.empty()) return;
    Question* current = nullptr;
    for (auto& chapter : structure.chapters)
      for (auto& unit : chapter.units)
        for (auto& item : unit.courses)
          for (auto& question : item.questions)
            if (question.id == learningQuestionId) current = &question;
    if (!current || !answerableQuestion(*current)) return;
    learningRunQuestionCounted = true;
    learningRunAnswered++;
    if (correct) learningRunCorrect++;
  }

  const LearningBest* bestFor(const std::string& courseId) const {
    auto it = learningBest.find(courseId);
    return it == learningBest.end() ? nullptr : &it->second;
  }

  std::string bestLabel(const std::string& courseId) const {
    const LearningBest* best = bestFor(courseId);
    if (!best) return "暂无成绩";
    return "历史最佳 " + std::to_string(best->bestAccuracy) + "% · " +
           std::to_string(best->bestCorrect) + "/" + std::to_string(best->bestTotal);
  }

  Course* currentCourse() {
    auto courses = allCoursesFlat();
    for (Course* course : courses) {
      if (unlockedCourseIds.count(course->id) && !completedCourseIds.count(course->id)) return course;
    }
    return nullptr;
  }

  void completeCurrentCourse() {
    auto courses = allCoursesFlat();
    for (std::size_t i = 0; i < courses.size(); ++i) {
      if (courses[i]->id != learningCourseId) continue;
      completedCourseIds.insert(courses[i]->id);
      unlockedCourseIds.insert(courses[i]->id);
      if (i + 1 < courses.size()) unlockedCourseIds.insert(courses[i + 1]->id);
      saveCourseProgress();
      return;
    }
  }

  void finishLearning() {
    if (learningRunFinished) return;
    learningRunFinished = true;
    ensureLearningStatsLoaded();
    Course* finished = nullptr;
    for (auto& chapter : structure.chapters)
      for (auto& unit : chapter.units)
        for (auto& item : unit.courses)
          if (item.id == learningCourseId) finished = &item;
    Question* current = nullptr;
    if (finished) {
      for (auto& item : finished->questions)
        if (item.id == learningQuestionId) current = &item;
    }
    if (current && !learningRunQuestionCounted && answerableQuestion(*current)) {
      if (learningAnswered) recordLearningAttempt(true);
      else if (learningWrongExplain) recordLearningAttempt(false);
    }
    const bool selfTest = learningSelfTest;
    if (!selfTest) completeCurrentCourse();
    learningComplete = true;
    learningQuestionId.clear();
    learningSelected = -1;
    learningAnswered = false;
    learningHintId.clear();
    stopAudioPlayback();
    learningRunBestRefreshed = false;
    if (!selfTest && finished && learningRunEligible > 0) {
      const int accuracy = static_cast<int>(std::lround(
          learningRunCorrect * 100.0 / learningRunEligible));
      const LearningBest* old = bestFor(finished->id);
      if (!old || accuracy > old->bestAccuracy) {
        LearningBest best;
        best.bestCorrect = learningRunCorrect;
        best.bestTotal = learningRunEligible;
        best.bestAccuracy = accuracy;
        best.updatedAt = std::time(nullptr) * 1000LL;
        learningBest[finished->id] = best;
        learningRunBestRefreshed = true;
        if (!saveLearningStats()) showToast("学习统计保存失败");
      }
    }
    showToast(selfTest ? "自测完成" : "本课完成");
  }
  bool answerDialogOpen = false;
  int answerEditIndex = -1;
  std::vector<std::string> answerDraft;
  std::string matchQuestionId;
  std::string readingQuestionId;
  int listenSel = -1;
  std::string listenAutoId;
  std::vector<int> matchLeftOrder;
  std::vector<int> matchRightOrder;
  std::vector<int> matchMatched;
  int matchSelLeft = -1;
  int matchSelRight = -1;
  char typeLearnInput[512] = {};
  bool typeLearnCorrect = false;
  std::string typeLearnQuestionId;
  int questionCorrectIndex = -1;
  std::string learningCourseId;
  std::string learningQuestionId;
  std::string learningQuestionRenderedId;
  std::string questionAudioAutoId;
  std::string learningHintId;
  ImVec2 learningHintPos{0, 0};
  bool learningHintJustOpened = false;
  int learningSelected = -1;
  bool learningAnswered = false;
  std::string arrangeQuestionId;
  std::vector<QuestionBlock> arrangePool;
  std::vector<QuestionBlock> arrangeSelected;
  std::vector<std::string> pickerSelected;
  char pickerSearch[256] = {};
  char vocabSearch[256] = {};
  int vocabPage = 1;
  bool vocabScrollTop = false;
  int pickerPage = 1;
  LexiconImportMode lexiconMode = LexiconImportMode::Skip;
  fs::path pendingLexiconFile;
  LexiconImportMode pendingLexiconMode = LexiconImportMode::Skip;
  bool lexiconDuplicatePrompt = false;
  std::vector<LexiconDuplicateGroup> pendingDuplicateGroupList;
  std::map<std::string, LexiconDuplicateChoice> pendingDuplicateChoices;
  char fontImportName[256] = {};

  enum class BrowserMode { ImportConlang, ExportConlang, ImportFont, ImportImage, ImportAudio,
                           ImportLexicon };
  BrowserMode browserMode = BrowserMode::ImportConlang;
  bool imageBrowserForEditor = false;
  bool audioBrowserForEditor = false;
  bool browserOpen = false;
  fs::path browserDir;
  char browserPathInput[1024] = {};
  char browserFileInput[256] = {};
  std::string browserError;
  std::vector<BrowserEntry> browserEntries;

  std::string toastText;
  double toastUntil = 0.0;

  void showToast(const std::string& text) {
    toastText = text;
    toastUntil = ImGui::GetTime() + 2.8;
  }

  void refreshProjects() { projects = store->listProjects(); }

  void loadStructure(const std::string& targetFolder) {
    ProjectSummary loaded;
    Structure loadedStructure;
    if (!store->loadProject(targetFolder, loaded, loadedStructure)) {
      showToast("项目读取失败");
      return;
    }
    folder = targetFolder;
    project = loaded;
    structure = std::move(loadedStructure);
    expanded.clear();
    for (const auto& chapter : structure.chapters) expanded.insert(chapter.id);
    screen = Screen::Structure;
  }

  Chapter* findChapter(const std::string& id) {
    for (auto& chapter : structure.chapters) if (chapter.id == id) return &chapter;
    return nullptr;
  }
  Unit* findUnit(Chapter* chapter, const std::string& id) {
    if (!chapter) return nullptr;
    for (auto& unit : chapter->units) if (unit.id == id) return &unit;
    return nullptr;
  }
  Course* findCourse(Unit* unit, const std::string& id) {
    if (!unit) return nullptr;
    for (auto& course : unit->courses) if (course.id == id) return &course;
    return nullptr;
  }

  Course* selectedCourse() {
    Chapter* chapter = findChapter(chapterId);
    Unit* unit = findUnit(chapter, unitId);
    return findCourse(unit, courseId);
  }

  bool persist() {
    ProjectSummary updated;
    if (!store->saveStructure(folder, structure, updated)) {
      showToast("写入 structure.json 失败");
      return false;
    }
    project = updated;
    refreshProjects();
    return true;
  }

  void openCardDialog(const std::string& target) {
    cardFolder = target;
    cardDialog = true;
  }

  void openModalText(ModalKind kind, const std::string& title, const std::string& initial,
                     const std::string& id1 = "", const std::string& id2 = "",
                     const std::string& id3 = "") {
    modal = kind;
    modalTitle = title;
    modalMessage.clear();
    modalId1 = id1;
    modalId2 = id2;
    modalId3 = id3;
    std::snprintf(modalInput, sizeof(modalInput), "%s", initial.c_str());
  }

  void openModalConfirm(ModalKind kind, const std::string& title, const std::string& message,
                        const std::string& id1 = "", const std::string& id2 = "",
                        const std::string& id3 = "") {
    modal = kind;
    modalTitle = title;
    modalMessage = message;
    modalId1 = id1;
    modalId2 = id2;
    modalId3 = id3;
  }

  void closeModal() { modal = ModalKind::None; }

  void applyModal() {
    const std::string value = modalInput;
    switch (modal) {
      case ModalKind::NewProject: {
        const std::string name = projectNameInput;
        if (name.empty()) { showToast("项目名称不能为空"); return; }
        ProjectSummary created = store->createProject(name, projectLineInput);
        if (created.folder.empty()) { showToast("创建项目失败"); return; }
        refreshProjects();
        loadStructure(created.folder);
        showToast("已创建项目");
        break;
      }
      case ModalKind::AddChapter:
        structure.chapters.push_back({Store::newUuid(), value.empty() ? "未命名章节" : value, {}});
        if (!persist()) return;
        expanded.insert(structure.chapters.back().id);
        showToast("已新建章节");
        break;
      case ModalKind::AddUnit: {
        Chapter* chapter = findChapter(modalId1);
        if (!chapter) return;
        chapter->units.push_back({Store::newUuid(), value.empty() ? "未命名单元" : value, {}});
        if (!persist()) return;
        showToast("已新建单元");
        break;
      }
      case ModalKind::AddCourse: {
        Chapter* chapter = findChapter(modalId1);
        Unit* unit = findUnit(chapter, modalId2);
        if (!unit) return;
        unit->courses.push_back({Store::newUuid(), value.empty() ? "未命名课程" : value, {}});
        if (!persist()) return;
        showToast("已新建课程");
        break;
      }
      case ModalKind::AddQuestion: {
        Course* course = selectedCourse();
        if (!course) return;
        course->questions.push_back({Store::newUuid(), value.empty() ? "未命名题目" : value});
        if (!persist()) return;
        showToast("已新建题目");
        break;
      }
      case ModalKind::RenameChapter: {
        Chapter* chapter = findChapter(modalId1);
        if (chapter) chapter->name = value.empty() ? "未命名章节" : value;
        if (!persist()) return;
        showToast("已重命名章节");
        break;
      }
      case ModalKind::RenameUnit: {
        Chapter* chapter = findChapter(modalId1);
        Unit* unit = findUnit(chapter, modalId2);
        if (unit) unit->name = value.empty() ? "未命名单元" : value;
        if (!persist()) return;
        showToast("已重命名单元");
        break;
      }
      case ModalKind::RenameCourse: {
        Chapter* chapter = findChapter(modalId1);
        Unit* unit = findUnit(chapter, modalId2);
        Course* course = findCourse(unit, modalId3);
        if (course) course->name = value.empty() ? "未命名课程" : value;
        if (!persist()) return;
        showToast("已重命名课程");
        break;
      }
      case ModalKind::ConfirmProject: {
        if (!store->deleteProject(modalId1)) { showToast("删除项目失败"); return; }
        refreshProjects();
        screen = Screen::Home;
        showToast("已删除项目");
        break;
      }
      case ModalKind::ConfirmChapter: {
        Chapter* chapter = findChapter(modalId1);
        if (chapter) structure.chapters.erase(structure.chapters.begin() +
            (chapter - &structure.chapters[0]));
        if (!persist()) return;
        showToast("已删除章节");
        break;
      }
      case ModalKind::ConfirmUnit: {
        Chapter* chapter = findChapter(modalId1);
        if (chapter) {
          auto it = std::find_if(chapter->units.begin(), chapter->units.end(),
                                 [&](const Unit& u) { return u.id == modalId2; });
          if (it != chapter->units.end()) chapter->units.erase(it);
        }
        if (!persist()) return;
        showToast("已删除单元");
        break;
      }
      case ModalKind::ConfirmCourse: {
        Chapter* chapter = findChapter(modalId1);
        Unit* unit = findUnit(chapter, modalId2);
        if (unit) {
          auto it = std::find_if(unit->courses.begin(), unit->courses.end(),
                                 [&](const Course& c) { return c.id == modalId3; });
          if (it != unit->courses.end()) unit->courses.erase(it);
        }
        const std::string deletedCourseId = modalId3;
        if (!persist()) return;
        deleteCourseResources(currentProjectDirectory(), deletedCourseId);
        if (screen == Screen::Course && courseId == modalId3) screen = Screen::Structure;
        showToast("已删除课程");
        break;
      }
      case ModalKind::ConfirmQuestion: {
        Course* course = selectedCourse();
        if (course) {
          auto it = std::find_if(course->questions.begin(), course->questions.end(),
                                 [&](const Question& q) { return q.id == modalId1; });
          if (it != course->questions.end()) course->questions.erase(it);
        }
        if (!persist()) return;
        showToast("已删除题目");
        break;
      }
      case ModalKind::ConfirmVocabulary: {
        if (vocabulary) {
          vocabulary->entries.erase(
              std::remove_if(vocabulary->entries.begin(), vocabulary->entries.end(),
                             [&](const VocabEntry& entry) { return entry.id == modalId1; }),
              vocabulary->entries.end());
          if (!vocabulary->save()) {
            showToast("写入 vocabulary.json 失败");
            return;
          }
        }
        screen = Screen::Vocabulary;
        showToast("已删除词汇");
        break;
      }
      case ModalKind::ConfirmPos: {
        ensurePosLoaded();
        if (posStore && posStore->remove(modalId1)) {
          showToast("已删除词性");
        } else {
          showToast("删除词性失败");
          return;
        }
        screen = Screen::Pos;
        break;
      }
      case ModalKind::ConfirmAudio: {
        if (courseAudioScope) ensureCourseAudioLoaded();
        else ensureAudioLoaded();
        AudioStore* store = courseAudioScope ? courseAudioStore.get() : audioStore.get();
        if (store) {
          std::string error;
          if (!modalId1.empty()) {
            if (!store->deleteAudio(modalId1, error)) { showToast(error); return; }
          } else if (!modalId2.empty()) {
            std::error_code ec;
            fs::remove(currentProjectDirectory() / pathFromUtf8(modalId2), ec);
          }
          showToast("已删除音频");
        }
        screen = Screen::Audios;
        break;
      }
      case ModalKind::ConfirmImage: {
        ensureImagesLoaded();
        if (imageStore) {
          std::string error;
          if (!modalId1.empty()) {
            if (!imageStore->deleteImage(modalId1, error)) { showToast(error); return; }
          } else if (!modalId2.empty()) {
            std::error_code ec;
            fs::remove(currentProjectDirectory() / pathFromUtf8(modalId2), ec);
          }
          showToast("已删除图片");
        }
        screen = Screen::Images;
        break;
      }
      case ModalKind::ConfirmFont: {
        if (fonts) {
          std::string error;
          if (!fonts->deleteFont(modalId1, error)) {
            showToast(error);
            return;
          }
          refreshVocabFont();
          showToast("已删除字体");
        }
        screen = Screen::Fonts;
        break;
      }
      case ModalKind::DiscardVocabulary:
        stopAudioPlayback();
        deletePendingImage();
        deletePendingAudio();
        screen = Screen::Vocabulary;
        break;
      default:
        break;
    }
    closeModal();
  }

  void togglePin(const std::string& targetFolder) {
    if (!store->togglePin(targetFolder)) { showToast("置顶状态保存失败"); return; }
    refreshProjects();
    for (const auto& p : projects) {
      if (p.folder == targetFolder) {
        showToast(p.pinned ? "已置顶" : "已取消置顶");
        break;
      }
    }
  }

  fs::path currentProjectDirectory() const { return store->projectDirectory(folder); }

  void ensureVocabularyLoaded() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty()) return;
    if (!vocabulary || vocabulary->projectDirectory != dir) loadVocabularyData();
  }

  void loadVocabularyData() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty()) {
      vocabulary.reset();
      fonts.reset();
      vocabFont = nullptr;
      return;
    }
    vocabulary = std::make_unique<VocabularyStore>(dir);
    fonts = std::make_unique<FontStore>(dir);
    refreshVocabFont();
  }

  void refreshVocabFont() {
    vocabFont = nullptr;
    if (!fonts || !fonts->activeFileValid()) return;
    const fs::path file = fonts->activeFilePath();
    if (file.empty()) return;
    ImFontConfig config;
    config.FontNo = 0;
    config.OversampleH = 2;
    config.OversampleV = 2;
    config.PixelSnapH = true;
    vocabFont = addFontFromPath(
        file, 22.0f, &config, ImGui::GetIO().Fonts->GetGlyphRangesChineseFull());
    if (!vocabFont) return;
    ImFontConfig merge;
    merge.MergeMode = true;
    merge.FontNo = 0;
    merge.OversampleH = 2;
    merge.OversampleV = 2;
    merge.PixelSnapH = true;
    const fs::path cjk = pathFromUtf8("/usr/share/fonts/noto-cjk/NotoSerifCJK-Regular.ttc");
    if (fs::exists(cjk)) {
      addFontFromPath(cjk, 22.0f, &merge,
                      ImGui::GetIO().Fonts->GetGlyphRangesChineseFull());
    }
    const fs::path ethiopic = pathFromUtf8("/usr/share/fonts/noto/NotoSansEthiopic-Regular.ttf");
    if (fs::exists(ethiopic)) {
      static const ImWchar ethiopicRanges[] = {0x1200, 0x137F, 0};
      ImFontConfig ethiopicMerge = merge;
      addFontFromPath(ethiopic, 22.0f, &ethiopicMerge, ethiopicRanges);
    }
    addLatinFallback(22.0f);
  }

  void openVocabulary() {
    loadVocabularyData();
    vocabPage = 1;
    screen = Screen::Vocabulary;
  }

  void openFonts() {
    loadVocabularyData();
    screen = Screen::Fonts;
  }

  void startNewVocabulary() {
    stopAudioPlayback();
    editEntry = VocabEntry{};
    editEntry.id = Store::newUuid();
    editEntry.type = "text";
    editEntry.meanings = {""};
    editEntry.codes = {""};
    editEntry.createdAt = editEntry.updatedAt = 0;
    editId = editEntry.id;
    editIsNew = true;
    editDirty = false;
    pendingImagePath.clear();
    originalImagePath.clear();
    removedImagePath.clear();
    pendingAudioPath.clear();
    originalAudioPath.clear();
    removedAudioPath.clear();
    ttsGeneratedAudio = false;
    screen = Screen::VocabularyEditor;
  }

  void editVocabulary(const std::string& id) {
    stopAudioPlayback();
    if (!vocabulary) loadVocabularyData();
    const VocabEntry* found = vocabulary ? vocabulary->find(id) : nullptr;
    if (!found) {
      showToast("词汇不存在");
      return;
    }
    editEntry = *found;
    ensurePosLoaded();
    if (posStore) {
      editEntry.posMeanings.erase(
          std::remove_if(editEntry.posMeanings.begin(), editEntry.posMeanings.end(),
                         [&](const PosMeaning& group) {
                           return !posStore->find(group.posId);
                         }),
          editEntry.posMeanings.end());
    }
    if (editEntry.meanings.empty()) editEntry.meanings.push_back("");
    if (editEntry.codes.empty()) editEntry.codes.push_back("");
    editId = id;
    editIsNew = false;
    editDirty = false;
    pendingImagePath.clear();
    removedImagePath.clear();
    originalImagePath.clear();
    if (!editEntry.image.empty()) {
      fs::path path = imageAbsolute(editEntry.image);
      if (fs::exists(path)) originalImagePath = utf8(path);
    }
    pendingAudioPath.clear();
    removedAudioPath.clear();
    originalAudioPath.clear();
    ttsGeneratedAudio = false;
    if (!editEntry.audio.empty()) {
      fs::path path = audioAbsolute(editEntry.audio);
      if (fs::exists(path)) originalAudioPath = utf8(path);
    }
    screen = Screen::VocabularyEditor;
  }

  void backFromEditor() {
    if (editDirty) {
      openModalConfirm(ModalKind::DiscardVocabulary, "放弃未保存修改",
                       "当前词汇有未保存的修改，确定返回列表吗？");
    } else {
      stopAudioPlayback();
      deletePendingImage();
      deletePendingAudio();
      screen = Screen::Vocabulary;
    }
  }

  void saveEditedVocabulary() {
    if (!vocabulary) loadVocabularyData();
    if (!vocabulary) return;
    std::string meaningError;
    if (!validateEditMeanings(&meaningError)) {
      showToast(meaningError);
      return;
    }
    if (editEntry.type == "image") {
      if (editEntry.image.empty() || editEntry.imageWidth <= 0 || editEntry.imageHeight <= 0) {
        showToast("自定义文字图片缺失，请先导入或手绘");
        return;
      }
      fs::path current = imageAbsolute(editEntry.image);
      if (current.empty() || !fs::exists(current)) {
        showToast("图片文件不存在");
        return;
      }
    } else {
      editEntry.image.clear();
      editEntry.imageWidth = 0;
      editEntry.imageHeight = 0;
    }
    if (editEntry.meanings.empty()) editEntry.meanings.push_back("");
    if (editEntry.codes.empty()) editEntry.codes.push_back("");
    for (const auto& code : editEntry.codes) {
      if (!validTokenCode(code)) {
        showToast("编码不能包含 #、< 或 >（会破坏 #<编码> 定界）：" + code);
        return;
      }
    }
    auto trimText = [](std::string value) {
      auto notSpace = [](unsigned char c) { return !std::isspace(c); };
      value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
      value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
      return value;
    };
    if (editEntry.posMeanings.empty()) {
      bool hasMeaning = false;
      for (const auto& meaning : editEntry.meanings) if (!trimText(meaning).empty()) hasMeaning = true;
      if (!hasMeaning) { showToast("至少填写一条释义"); return; }
    } else {
      std::vector<PosMeaning> validGroups;
      std::vector<std::string> aggregate;
      for (const auto& pos : posStore->entries) {
        PosMeaning* group = findPosMeaning(pos.id);
        if (!group) continue;
        PosMeaning cleaned;
        cleaned.posId = pos.id;
        for (const auto& meaning : group->meanings) {
          const std::string value = trimText(meaning);
          if (value.empty()) continue;
          cleaned.meanings.push_back(value);
          if (std::find(aggregate.begin(), aggregate.end(), value) == aggregate.end()) {
            aggregate.push_back(value);
          }
        }
        if (cleaned.meanings.empty()) {
          showToast("词性「" + pos.name + "」至少填写一条释义");
          return;
        }
        validGroups.push_back(std::move(cleaned));
      }
      if (validGroups.empty()) {
        showToast("请选择至少一个词性");
        return;
      }
      editEntry.posMeanings = std::move(validGroups);
      editEntry.meanings = std::move(aggregate);
    }
    if (editEntry.type == "text" && editEntry.text.empty()) {
      showToast("文本词语不能为空"); return;
    }
    if (editEntry.type == "unicode") {
      for (auto& cp : editEntry.codepoints) cp = normalizeCodepoint(cp);
      editEntry.codepoints.erase(
          std::remove_if(editEntry.codepoints.begin(), editEntry.codepoints.end(),
                         [](const std::string& cp) { return cp.empty(); }),
          editEntry.codepoints.end());
      if (editEntry.codepoints.empty()) {
        showToast("至少填写一个有效 Unicode 码点"); return;
      }
    }
    if (editEntry.type == "combo") {
      std::vector<std::string> valid;
      for (const auto& id : editEntry.parts) {
        if (id != editEntry.id && vocabulary->find(id)) valid.push_back(id);
      }
      editEntry.parts = valid;
      if (editEntry.parts.size() < 2) {
        showToast("组合词至少需要两个部分"); return;
      }
    }
    if (!editEntry.audio.empty()) {
      fs::path audioPath = audioAbsolute(editEntry.audio);
      if (audioPath.empty() || !fs::exists(audioPath)) {
        showToast("音频文件不存在");
        return;
      }
      if (editEntry.audioDuration <= 0) {
        int detectedDuration = 0;
        loadAudioDuration(audioPath, detectedDuration);
        editEntry.audioDuration = detectedDuration;
      }
      if (editEntry.audioStart < 0.0 || editEntry.audioEnd <= editEntry.audioStart ||
          editEntry.audioEnd - editEntry.audioStart < 100.0 ||
          editEntry.audioEnd > editEntry.audioDuration) {
        showToast("示例发音裁剪区间无效");
        return;
      }
    } else {
      editEntry.audioStart = 0.0;
      editEntry.audioEnd = 0.0;
      editEntry.audioDuration = 0;
    }
    editEntry.updatedAt = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    if (editEntry.createdAt <= 0) editEntry.createdAt = editEntry.updatedAt;
    VocabEntry* existing = vocabulary->find(editEntry.id);
    if (existing) *existing = editEntry;
    else vocabulary->entries.push_back(editEntry);
    if (!vocabulary->save()) { showToast("写入 vocabulary.json 失败"); return; }
    std::error_code cleanupEc;
    fs::path currentImage = imageAbsolute(editEntry.image);
    if (!originalImagePath.empty() &&
        (editEntry.image.empty() || utf8(currentImage) != originalImagePath)) {
      fs::remove(pathFromUtf8(originalImagePath), cleanupEc);
    }
    if (!removedImagePath.empty()) fs::remove(imageAbsolute(removedImagePath), cleanupEc);
    fs::path currentAudio = audioAbsolute(editEntry.audio);
    if (!originalAudioPath.empty() &&
        (editEntry.audio.empty() || utf8(currentAudio) != originalAudioPath)) {
      // Drop the registry entry of a replaced TTS-generated file (name is prefixed
      // with TTS：) so audios.json does not accumulate dead pending_tts_* rows.
      if (originalAudioPath.find("pending_tts_") != std::string::npos) {
        ensureAudioLoaded();
        if (audioStore) {
          const std::string oldRelative = utf8(fs::path(pathFromUtf8(originalAudioPath))
                                                   .lexically_relative(currentProjectDirectory()));
          if (AudioEntry* oldAudio = audioStore->findByFile(oldRelative)) {
            std::string ignored;
            audioStore->deleteAudio(oldAudio->id, ignored);
          }
        }
      }
      fs::remove(pathFromUtf8(originalAudioPath), cleanupEc);
    }
    if (!removedAudioPath.empty()) fs::remove(audioAbsolute(removedAudioPath), cleanupEc);
    if (ttsGeneratedAudio && !editEntry.audio.empty()) {
      // Generated example audio is a first-class project resource: register it in
      // audios.json once the vocabulary entry has been saved successfully.
      ensureAudioLoaded();
      fs::path generated = audioAbsolute(editEntry.audio);
      if (audioStore && fs::exists(generated) && !audioStore->findByFile(editEntry.audio)) {
        if (AudioEntry* registered = audioStore->registerFile(generated)) {
          registered->name = "TTS：" + ttsPhoneticText(editEntry);
          audioStore->save();
          std::fprintf(stderr, "FORGE_TTS registered audio id=%s file=%s\n",
                       registered->id.c_str(), editEntry.audio.c_str());
        }
      }
    }
    ttsGeneratedAudio = false;
    pendingImagePath.clear();
    originalImagePath.clear();
    removedImagePath.clear();
    pendingAudioPath.clear();
    originalAudioPath.clear();
    removedAudioPath.clear();
    stopAudioPlayback();
    vocabulary->load();
    editDirty = false;
    screen = Screen::Vocabulary;
    showToast("词汇已保存");
  }

  PosMeaning* findPosMeaning(const std::string& posId) {
    for (auto& group : editEntry.posMeanings) {
      if (group.posId == posId) return &group;
    }
    return nullptr;
  }

  void togglePosMeaning(const std::string& posId, bool selected) {
    if (!posStore) return;
    const PosEntry* pos = posStore->find(posId);
    if (!pos) return;
    PosMeaning* group = findPosMeaning(posId);
    if (selected && !group) {
      const bool wasEmpty = editEntry.posMeanings.empty();
      PosMeaning created;
      created.posId = posId;
      if (wasEmpty) {
        for (const auto& meaning : editEntry.meanings) {
          if (!meaning.empty()) created.meanings.push_back(meaning);
        }
      }
      if (created.meanings.empty()) created.meanings.push_back("");
      editEntry.posMeanings.push_back(std::move(created));
      editDirty = true;
    } else if (!selected && group) {
      if (!group->meanings.empty() && !group->meanings.front().empty()) {
        showToast("已取消选择「" + pos->name + "」，保存后该组释义不再写入");
      }
      editEntry.posMeanings.erase(
          std::remove_if(editEntry.posMeanings.begin(), editEntry.posMeanings.end(),
                         [&](const PosMeaning& item) { return item.posId == posId; }),
          editEntry.posMeanings.end());
      editDirty = true;
    }
  }

  bool validateEditMeanings(std::string* error) {
    auto trimText = [](std::string value) {
      auto notSpace = [](unsigned char c) { return !std::isspace(c); };
      value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
      value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
      return value;
    };
    if (editEntry.posMeanings.empty()) {
      for (const auto& meaning : editEntry.meanings) {
        if (!trimText(meaning).empty()) return true;
      }
      if (error) *error = "至少填写一条释义";
      return false;
    }
    ensurePosLoaded();
    bool any = false;
    if (posStore) {
      for (const auto& pos : posStore->entries) {
        PosMeaning* group = findPosMeaning(pos.id);
        if (!group) continue;
        bool has = false;
        for (const auto& meaning : group->meanings) {
          if (!trimText(meaning).empty()) has = true;
        }
        if (!has) {
          if (error) *error = "词性「" + pos.name + "」至少填写一条释义";
          return false;
        }
        any = true;
      }
    }
    if (!any) {
      if (error) *error = "请选择至少一个词性";
      return false;
    }
    return true;
  }

  std::string questionSentence(const Question& question) {
    std::string sentence;
    if (vocabulary) {
      for (const auto& segment : question.segments) {
        if (segment.kind == "word") {
          for (const auto& entry : vocabulary->entries) {
            if (entry.id != segment.vocabId) continue;
            std::string name = displayName(entry, vocabulary->entries);
            if (entry.type == "image") {
              name = entry.codes.empty() ? std::string() : entry.codes.front();
              if (name.empty() && !entry.meanings.empty()) name = entry.meanings.front();
              if (name.empty()) name = "〔图片〕";
            }
            if (!name.empty()) {
              if (!sentence.empty() && !std::isspace(static_cast<unsigned char>(sentence.back()))) {
                sentence += " ";
              }
              sentence += name;
            }
            break;
          }
        } else if (segment.kind == "punct") {
          sentence += segment.text;
        }
      }
    }
    if (sentence.empty()) sentence = question.sentence;
    return sentence;
  }

  void openQuestionEditor(const std::string& questionId) {
    Course* course = selectedCourse();
    if (!course) return;
    if (!vocabulary) loadVocabularyData();
    questionIsNew = questionId.empty();
    if (questionIsNew) {
      editQuestion = Question{};
      editQuestion.id = Store::newUuid();
      editQuestion.name = "未命名题目";
      editQuestion.type = "translation_choice";
      editQuestion.options = {"", "", "", ""};
      editQuestion.correctIndex = -1;
    } else {
      Question* found = nullptr;
      for (auto& question : course->questions) {
        if (question.id == questionId) { found = &question; break; }
      }
      if (!found) { showToast("题目不存在"); return; }
      editQuestion = *found;
      if (editQuestion.segments.empty()) {
        for (const auto& part : editQuestion.parts) editQuestion.segments.push_back({"word", part, ""});
      }
      if (editQuestion.audioEnd <= editQuestion.audioStart) {
        editQuestion.audioStart = 0;
        editQuestion.audioEnd = editQuestion.audioDuration;
      }
      while (editQuestion.options.size() < 4) editQuestion.options.push_back("");
    }
    tokenTexts.clear();
    tokenCursors.clear();
    tokenErrors.clear();
    sentenceTokenItems.clear();
    sentenceTouched = false;
    for (const auto& segment : editQuestion.segments) {
      QuestionOptionItem item;
      if (segment.kind == "word") {
        item.kind = "vocab";
        item.vocabId = segment.vocabId;
      } else {
        item.kind = "text";
        item.text = segment.text;
      }
      sentenceTokenItems.push_back(item);
    }
    {
      const std::string sentence = questionSentence(editQuestion);
      std::snprintf(sentenceTokenMirror, sizeof(sentenceTokenMirror), "%s", sentence.c_str());
    }
    questionCorrectIndex = editQuestion.correctIndex;
    std::string acceptedText;
    for (const auto& value : editQuestion.acceptedAnswers) {
      if (!acceptedText.empty()) acceptedText += "\n";
      acceptedText += value;
    }
    std::snprintf(typeAnswersInput, sizeof(typeAnswersInput), "%s", acceptedText.c_str());
    std::snprintf(cardWordInput, sizeof(cardWordInput), "%s", editQuestion.card.word.c_str());
    std::snprintf(cardPronInput, sizeof(cardPronInput), "%s", editQuestion.card.pron.c_str());
    std::snprintf(cardDefInput, sizeof(cardDefInput), "%s", editQuestion.card.def.c_str());
    std::snprintf(cardDetailInput, sizeof(cardDetailInput), "%s", editQuestion.card.detail.c_str());
    std::snprintf(clozeTextInput, sizeof(clozeTextInput), "%s", editQuestion.clozeText.c_str());
    clozePromptItems = editQuestion.promptItems;
    if (clozePromptItems.empty() && !editQuestion.prompt.empty()) {
      QuestionOptionItem item;
      item.kind = "text";
      item.text = editQuestion.prompt;
      clozePromptItems.push_back(item);
    }
    std::snprintf(clozePromptInput, sizeof(clozePromptInput), "%s",
                  optionMirror(clozePromptItems).c_str());
    clozeCandidateItems.clear();
    for (int i = 0; i < 4; ++i) {
      std::vector<QuestionOptionItem> group;
      if (i < static_cast<int>(editQuestion.clozeItems.size())) {
        group = editQuestion.clozeItems[i];
      }
      if (group.empty() && i < static_cast<int>(editQuestion.options.size()) &&
          !editQuestion.options[i].empty()) {
        QuestionOptionItem item;
        item.kind = "text";
        item.text = editQuestion.options[i];
        group.push_back(item);
      }
      clozeCandidateItems.push_back(group);
      bool hasVocab = false;
      for (const auto& item : group) if (item.kind == "vocab") hasVocab = true;
      const std::string value = hasVocab
          ? optionMirror(group)
          : (i < static_cast<int>(editQuestion.options.size()) ? editQuestion.options[i] : "");
      std::snprintf(clozeOptionsInput[i], sizeof(clozeOptionsInput[i]), "%s", value.c_str());
    }
    for (int i = 0; i < 4; ++i) clozeChecks[i] = false;
    for (int index : editQuestion.clozeOrder) {
      if (index >= 0 && index < static_cast<int>(editQuestion.clozeItems.size())) {
        clozeChecks[index] = true;
      }
    }
    std::snprintf(customLabelInput, sizeof(customLabelInput), "%s",
                  editQuestion.customLabel.c_str());
    std::snprintf(customBodyInput, sizeof(customBodyInput), "%s",
                  editQuestion.customBody.c_str());
    std::snprintf(customPromptInput, sizeof(customPromptInput), "%s",
                  editQuestion.prompt.c_str());
    std::snprintf(readingPassageInput, sizeof(readingPassageInput), "%s", editQuestion.passage.c_str());
    std::snprintf(explainInput, sizeof(explainInput), "%s", editQuestion.explain.c_str());
    std::snprintf(ttsTextInput, sizeof(ttsTextInput), "%s", editQuestion.tts.c_str());
    std::snprintf(ttsLangInput, sizeof(ttsLangInput), "%s", editQuestion.ttsLang.c_str());
    std::snprintf(readingPromptInput, sizeof(readingPromptInput), "%s", editQuestion.prompt.c_str());
    readingMode = editQuestion.answerMode == "type" ? 1 : 0;
    std::snprintf(arrangePromptInput, sizeof(arrangePromptInput), "%s",
                  editQuestion.prompt.c_str());
    for (int i = 0; i < 4; ++i) {
      std::string value = i < static_cast<int>(editQuestion.options.size())
                              ? editQuestion.options[i] : "";
      if (i < static_cast<int>(editQuestion.optionItems.size())) {
        bool hasVocab = false;
        for (const auto& item : editQuestion.optionItems[i]) {
          if (item.kind == "vocab") hasVocab = true;
        }
        if (hasVocab) value = optionMirror(editQuestion.optionItems[i]);
      }
      std::snprintf(questionOptions[i], sizeof(questionOptions[i]), "%s", value.c_str());
    }
    questionDirty = false;
    screen = Screen::QuestionEditor;
  }

  void ensureQuestionAudioScoped() {
    if (editQuestion.audio.empty()) return;
    if (isCourseAudioPath(currentProjectDirectory(), courseId, editQuestion.audio)) {
      const fs::path existing = audioAbsolute(editQuestion.audio);
      if (fs::is_regular_file(existing)) {
        AudioStore store(currentProjectDirectory(), courseId);
        store.registerFile(existing);
      }
      return;
    }
    fs::path source = audioAbsolute(editQuestion.audio);
    if (!fs::is_regular_file(source)) return;
    fs::path copied;
    std::string error;
    if (!copyAudioToCourse(currentProjectDirectory(), courseId, source, editQuestion.id,
                           copied, error)) {
      showToast("无法复制到课程音频目录：" + error);
      return;
    }
    fs::path relative = copied.lexically_relative(currentProjectDirectory());
    if (!relative.empty()) editQuestion.audio = relative.generic_string();
    if (editQuestion.audioDuration <= 0) {
      int duration = 0;
      loadAudioDuration(copied, duration);
      editQuestion.audioDuration = duration;
    }
    AudioStore store(currentProjectDirectory(), courseId);
    store.registerFile(copied);
  }

  void saveQuestion() {
    editQuestion.explain = explainInput;
    // tts/ttsLang are stored for every type (HTML keeps them on all questions);
    // only the listen editor exposes inputs, but open/save round-trips the rest.
    editQuestion.tts = trimCopy(ttsTextInput);
    editQuestion.ttsLang = trimCopy(ttsLangInput);
    Course* course = selectedCourse();
    if (!course) return;
    ensureQuestionAudioScoped();
    ensureQuestionImageScoped();
    ensureOptionImagesScoped();
    if (hasTokenErrors()) { showToast(firstTokenError()); return; }
    auto trim = [](std::string value) {
      auto notSpace = [](unsigned char c) { return !std::isspace(c); };
      value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
      value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
      return value;
    };
    if (editQuestion.type == "dialog") {
      editQuestion.prompt = trim(arrangePromptInput);
      std::vector<DialogLine> lines;
      bool hasLineText = false;
      for (auto& line : editQuestion.lines) {
        line.who = trim(line.who);
        line.text = trim(line.text);
        if (line.who.empty() && line.text.empty()) continue;
        lines.push_back(line);
        if (!line.text.empty()) hasLineText = true;
      }
      if (!hasLineText && editQuestion.image.empty()) {
        showToast("对话里至少需要一句台词，或添加题目图片"); return;
      }
      editQuestion.lines = lines;
      editQuestion.options.clear();
      for (int i = 0; i < 4; ++i) {
        std::string value = trim(std::string(questionOptions[i]));
        if (!optionFilled(i, questionOptions[i])) {
          showToast("每个选项至少填写文字或附图");
          return;
        }
        editQuestion.options.push_back(value);
      }
      if (questionCorrectIndex < 0 || questionCorrectIndex > 3) {
        showToast("请选择一个正确答案");
        return;
      }
      while (editQuestion.optionItems.size() < 4) editQuestion.optionItems.push_back({});
      for (int i = 0; i < 4; ++i) {
        std::string mirrored = optionMirror(editQuestion.optionItems[i]);
        if (mirrored != editQuestion.options[i]) {
          const std::string image = optionImageFor(i);
          editQuestion.optionItems[i].clear();
          QuestionOptionItem textItem;
          textItem.kind = "text";
          textItem.image = image;
          textItem.text = editQuestion.options[i];
          editQuestion.optionItems[i].push_back(textItem);
        }
      }
      {
        bool hasVocabItem = false;
        for (const auto& group : editQuestion.optionItems) {
          for (const auto& item : group) {
            if (item.kind == "vocab") hasVocabItem = true;
          }
        }
        if (!hasVocabItem && !hasAnyOptionImage()) editQuestion.optionItems.clear();
      }
      editQuestion.correctIndex = questionCorrectIndex;
      editQuestion.hintsEnabled = false;
      editQuestion.name = editQuestion.prompt.empty()
          ? (editQuestion.lines.empty() ? "选择对话" : editQuestion.lines.front().text)
          : editQuestion.prompt;
      if (questionIsNew) { course->questions.push_back(editQuestion); questionIsNew = false; }
      else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("对话题已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "listen") {
      editQuestion.prompt = trim(arrangePromptInput);
      if (editQuestion.audio.empty() && editQuestion.tts.empty()) {
        showToast("请先选择或录制音频，或填写朗读文本（TTS）");
        return;
      }
      if (!editQuestion.audio.empty() &&
          !fs::exists(currentProjectDirectory() / pathFromUtf8(editQuestion.audio))) {
        showToast("音频文件不存在，请重新选择或移除后改用 TTS");
        return;
      }
      if (editQuestion.audio.empty()) {
        editQuestion.audioDuration = 0;
        editQuestion.audioStart = 0;
        editQuestion.audioEnd = 0;
      }
      for (int i = 0; i < 4; ++i) {
        editQuestion.options.clear();
        for (int j = 0; j < 4; ++j) {
          std::string value = trim(questionOptions[j]);
          if (!optionFilled(j, questionOptions[j])) {
            showToast("每个选项至少填写文字或附图");
            return;
          }
          editQuestion.options.push_back(value);
        }
      }
      if (questionCorrectIndex < 0 || questionCorrectIndex > 3) { showToast("请选择一个正确答案"); return; }
      while (editQuestion.optionItems.size() < 4) editQuestion.optionItems.push_back({});
      for (int i = 0; i < 4; ++i) {
        std::string mirrored = optionMirror(editQuestion.optionItems[i]);
        if (mirrored != editQuestion.options[i]) {
          const std::string image = optionImageFor(i);
          editQuestion.optionItems[i].clear();
          QuestionOptionItem textItem;
          textItem.kind = "text";
          textItem.image = image;
          textItem.text = editQuestion.options[i];
          editQuestion.optionItems[i].push_back(textItem);
        }
      }
      bool hasVocabItem = false;
      for (const auto& group : editQuestion.optionItems) {
        for (const auto& item : group) {
          if (item.kind == "vocab") hasVocabItem = true;
        }
      }
      if (!hasVocabItem && !hasAnyOptionImage()) editQuestion.optionItems.clear();
      editQuestion.correctIndex = questionCorrectIndex;
      editQuestion.hintsEnabled = false;
      editQuestion.name = (editQuestion.prompt.empty() ? "听音选择" : editQuestion.prompt) +
                          " · " + editQuestion.options[questionCorrectIndex];
      if (questionIsNew) { course->questions.push_back(editQuestion); questionIsNew = false; }
      else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("听音题已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "custom") {
      const std::string label = trim(customLabelInput);
      if (label.empty()) { showToast("请填写自定义题型名称"); return; }
      editQuestion.customLabel = label;
      editQuestion.customBody = customBodyInput;
      const std::string prompt = trim(customPromptInput);
      editQuestion.prompt = prompt;
      editQuestion.name = label;
      const std::string mode = editQuestion.customMode;
      editQuestion.acceptedAnswers.clear();
      editQuestion.options.clear();
      editQuestion.answers.clear();
      editQuestion.correctIndex = -1;
      if (mode == "choice") {
        editQuestion.blocks.clear();
        for (int i = 0; i < 4; ++i) {
          if (!optionFilled(i, questionOptions[i])) {
            showToast("每个选项至少填写文字或附图");
            return;
          }
          editQuestion.options.push_back(trim(questionOptions[i]));
        }
        if (questionCorrectIndex < 0 || questionCorrectIndex > 3) {
          showToast("请选择一个正确答案");
          return;
        }
        editQuestion.correctIndex = questionCorrectIndex;
        while (editQuestion.optionItems.size() < 4) editQuestion.optionItems.push_back({});
        for (int i = 0; i < 4; ++i) {
          std::string mirrored = optionMirror(editQuestion.optionItems[i]);
          if (mirrored != editQuestion.options[i]) {
            const std::string image = optionImageFor(i);
            editQuestion.optionItems[i].clear();
            QuestionOptionItem textItem;
            textItem.kind = "text";
            textItem.image = image;
            textItem.text = editQuestion.options[i];
            editQuestion.optionItems[i].push_back(textItem);
          }
        }
        bool hasVocabItem = false;
        for (const auto& group : editQuestion.optionItems) {
          for (const auto& item : group) if (item.kind == "vocab") hasVocabItem = true;
        }
        if (!hasVocabItem && !hasAnyOptionImage()) editQuestion.optionItems.clear();
      } else if (mode == "type") {
        editQuestion.optionItems.clear();
        std::istringstream input(typeAnswersInput);
        std::string line;
        while (std::getline(input, line)) {
          const std::string value = trim(line);
          if (!value.empty()) editQuestion.acceptedAnswers.push_back(value);
        }
        if (editQuestion.acceptedAnswers.empty()) {
          showToast("至少填写一条可接受答案");
          return;
        }
        editQuestion.blocks.clear();
      } else if (mode == "blocks") {
        editQuestion.optionItems.clear();
        for (const auto& block : editQuestion.blocks) {
          if (trim(block.text).empty()) { showToast("词块文本不能为空"); return; }
        }
        int okCount = 0;
        for (const auto& block : editQuestion.blocks) if (block.ok) ++okCount;
        if (okCount < 2) { showToast("至少需要两个正确词块"); return; }
      } else {
        editQuestion.blocks.clear();
        editQuestion.optionItems.clear();
      }
      if (questionIsNew) {
        course->questions.push_back(editQuestion);
        questionIsNew = false;
      } else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("自定义题型已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "cloze") {
      std::string text = trim(clozeTextInput);
      const int blanks = clozeBlankCount(text);
      if (blanks < 1 || blanks > 4) { showToast("空格数需为 1..4"); return; }
      std::vector<std::string> options;
      std::vector<int> order;
      std::vector<std::vector<QuestionOptionItem>> clozeItemGroups;
      int compactIndex[4] = {-1, -1, -1, -1};
      for (int i = 0; i < 4; ++i) {
        std::string value = trim(clozeOptionsInput[i]);
        if (!value.empty()) {
          compactIndex[i] = static_cast<int>(options.size());
          options.push_back(value);
          while (clozeCandidateItems.size() < 4) clozeCandidateItems.push_back({});
          std::vector<QuestionOptionItem> group = clozeCandidateItems[i];
          bool hasVocab = false;
          for (const auto& item : group) if (item.kind == "vocab") hasVocab = true;
          if (!hasVocab || optionMirror(group) != value) {
            group.clear();
            QuestionOptionItem textItem;
            textItem.kind = "text";
            textItem.text = value;
            group.push_back(textItem);
          }
          clozeItemGroups.push_back(group);
        } else if (clozeChecks[i]) {
          showToast("勾选的正确词不能为空");
          return;
        }
      }
      for (int i = 0; i < 4; ++i) {
        if (clozeChecks[i] && compactIndex[i] >= 0) order.push_back(compactIndex[i]);
      }
      if (options.size() < 2) { showToast("至少填写两个候选词"); return; }
      if (static_cast<int>(order.size()) != blanks) { showToast("正确词数量必须等于空格数"); return; }
      editQuestion.clozeText = text;
      const std::string prompt = trim(clozePromptInput);
      editQuestion.prompt = prompt;
      editQuestion.promptItems.clear();
      bool promptHasVocab = false;
      for (const auto& item : clozePromptItems) if (item.kind == "vocab") promptHasVocab = true;
      if (promptHasVocab && optionMirror(clozePromptItems) == prompt) {
        editQuestion.promptItems = clozePromptItems;
      }
      editQuestion.name = prompt.empty() ? text.substr(0, 40) : prompt;
      editQuestion.options = options;
      editQuestion.clozeOrder = order;
      editQuestion.clozeItems = clozeItemGroups;
      bool anyVocab = false;
      for (const auto& group : clozeItemGroups)
        for (const auto& item : group) if (item.kind == "vocab") anyVocab = true;
      if (!anyVocab) editQuestion.clozeItems.clear();
      editQuestion.correctIndex = -1;
      editQuestion.optionItems.clear();
      if (!persist()) return;
      showToast("选词填空已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "reading") {
      editQuestion.passage = trim(readingPassageInput);
      if (editQuestion.passage.empty() && editQuestion.image.empty()) {
        showToast("请填写短文正文，或添加题目图片"); return;
      }
      editQuestion.answerMode = readingMode == 1 ? "type" : "choice";
      editQuestion.prompt = trim(readingPromptInput);
      editQuestion.name = editQuestion.prompt.empty()
          ? (editQuestion.passage.empty() ? "题目图片"
             : editQuestion.passage.substr(0, 40)) : editQuestion.prompt;
      editQuestion.hintsEnabled = true;
      if (editQuestion.answerMode == "choice") {
        editQuestion.options.clear();
        for (int i = 0; i < 4; ++i) {
          if (!optionFilled(i, questionOptions[i])) {
            showToast("每个选项至少填写文字或附图");
            return;
          }
          editQuestion.options.push_back(trim(questionOptions[i]));
        }
        if (questionCorrectIndex < 0 || questionCorrectIndex > 3) {
          showToast("请选择一个正确答案"); return;
        }
        editQuestion.correctIndex = questionCorrectIndex;
        editQuestion.acceptedAnswers.clear();
        while (editQuestion.optionItems.size() < 4) editQuestion.optionItems.push_back({});
        for (int i = 0; i < 4; ++i) {
          std::string mirrored = optionMirror(editQuestion.optionItems[i]);
          if (mirrored != editQuestion.options[i]) {
            const std::string image = optionImageFor(i);
            editQuestion.optionItems[i].clear();
            QuestionOptionItem textItem;
            textItem.kind = "text";
            textItem.image = image;
            textItem.text = editQuestion.options[i];
            editQuestion.optionItems[i].push_back(textItem);
          }
        }
        {
          bool hasVocabItem = false;
          for (const auto& group : editQuestion.optionItems) {
            for (const auto& item : group) {
              if (item.kind == "vocab") hasVocabItem = true;
            }
          }
          if (!hasVocabItem && !hasAnyOptionImage()) editQuestion.optionItems.clear();
        }
      } else {
        std::vector<std::string> accepted;
        std::istringstream input(typeAnswersInput);
        std::string line;
        while (std::getline(input, line)) {
          line = trim(line); if (!line.empty()) accepted.push_back(line);
        }
        if (accepted.empty()) { showToast("请至少填写一条可接受答案"); return; }
        editQuestion.acceptedAnswers = accepted;
        editQuestion.options.clear();
        editQuestion.optionItems.clear();
        editQuestion.correctIndex = -1;
      }
      if (!persist()) return;
      showToast("阅读短文已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "card") {
      syncSentenceFromTokenItems();
      editQuestion.card.word = trim(cardWordInput);
      editQuestion.card.pron = trim(cardPronInput);
      editQuestion.card.def = trim(cardDefInput);
      editQuestion.card.detail = cardDetailInput;
      if (!editQuestion.card.wordVocabId.empty() && vocabulary) {
        const VocabEntry* wordEntry = vocabulary->find(editQuestion.card.wordVocabId);
        const std::string mirror = wordEntry ? vocabWordMirror(*wordEntry) : std::string();
        if (!wordEntry || wordEntry->type != "image" || mirror != editQuestion.card.word) {
          editQuestion.card.wordVocabId.clear();
        }
      }
      if (editQuestion.card.word.empty() && editQuestion.card.def.empty()
          && editQuestion.image.empty()) {
        showToast("词形、释义或题目图片至少填写一个"); return;
      }
      editQuestion.name = editQuestion.card.word.empty() && editQuestion.card.def.empty()
          ? "题目图片" : editQuestion.card.word + " · " + editQuestion.card.def;
      editQuestion.hintsEnabled = false;
      if (questionIsNew) { course->questions.push_back(editQuestion); questionIsNew = false; }
      else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("新知卡片已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "type") {
      std::string prompt = trim(arrangePromptInput);
      if (prompt.empty()) { showToast("请填写题干"); return; }
      std::vector<std::string> accepted;
      std::istringstream input(typeAnswersInput);
      std::string line;
      while (std::getline(input, line)) {
        line = trim(line);
        if (!line.empty()) accepted.push_back(line);
      }
      if (accepted.empty()) { showToast("请至少填写一条可接受答案"); return; }
      bool hasPromptVocab = false;
      for (const auto& item : editQuestion.promptItems) {
        if (item.kind == "vocab") hasPromptVocab = true;
      }
      if (!hasPromptVocab) {
        editQuestion.promptItems.clear();
      }
      for (auto& rule : editQuestion.warn) {
        rule.match = trim(rule.match);
        rule.text = trim(rule.text);
        if (rule.match.empty()) { showToast("差一点提示的触发写法不能为空"); return; }
        if (std::find(accepted.begin(), accepted.end(), rule.match) != accepted.end()) {
          showToast("触发写法不能与可接受答案重复"); return;
        }
      }
      for (std::size_t i = 0; i < editQuestion.warn.size(); ++i) {
        for (std::size_t j = i + 1; j < editQuestion.warn.size(); ++j) {
          if (editQuestion.warn[i].match == editQuestion.warn[j].match) {
            showToast("触发写法不能重复"); return;
          }
        }
      }
      editQuestion.prompt = prompt;
      editQuestion.acceptedAnswers = accepted;
      editQuestion.name = prompt + " → " + accepted.front();
      editQuestion.hintsEnabled = false;
      if (questionIsNew) { course->questions.push_back(editQuestion); questionIsNew = false; }
      else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("输入题已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "match") {
      if (editQuestion.pairs.size() < 2) { showToast("至少需要 2 对配对"); return; }
      for (auto& pair : editQuestion.pairs) {
        pair.left = trim(pair.left);
        pair.right = trim(pair.right);
        if (pair.left.empty() || pair.right.empty()) { showToast("每对左右都不能为空"); return; }
        auto normalizeSide = [&](std::vector<QuestionOptionItem>& items,
                                 const std::string& text) {
          bool hasVocab = false;
          for (const auto& item : items) {
            if (item.kind == "vocab") hasVocab = true;
          }
          if (!hasVocab || optionMirror(items) != text) {
            items.clear();
          }
        };
        normalizeSide(pair.leftItems, pair.left);
        normalizeSide(pair.rightItems, pair.right);
      }
      editQuestion.prompt = trim(arrangePromptInput);
      editQuestion.name = (editQuestion.prompt.empty() ? "配对" : editQuestion.prompt) +
                          " · " + std::to_string(editQuestion.pairs.size()) + " 对";
      editQuestion.hintsEnabled = false;
      if (questionIsNew) { course->questions.push_back(editQuestion); questionIsNew = false; }
      else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("配对题已保存");
      screen = Screen::Course;
      return;
    }
    if (editQuestion.type == "arrange") {
      std::string prompt = trim(arrangePromptInput);
      if (prompt.empty()) { showToast("请填写题干/释义"); return; }
      for (auto& block : editQuestion.blocks) {
        block.text = trim(block.text);
        if (block.text.empty()) { showToast("词块文本不能为空"); return; }
        if (block.id.empty()) block.id = Store::newUuid();
      }
      if (editQuestion.answers.empty()) { showToast("请至少添加一个答案"); return; }
      for (const auto& answer : editQuestion.answers) {
        if (answer.size() < 2) { showToast("每个答案至少 2 个词块"); return; }
        std::set<std::string> seen;
        for (const auto& id : answer) {
          if (!seen.insert(id).second) { showToast("同一答案不能重复词块"); return; }
          bool exists = false;
          for (const auto& block : editQuestion.blocks) if (block.id == id) exists = true;
          if (!exists) { showToast("答案引用了已删除的词块"); return; }
        }
      }
      editQuestion.prompt = prompt;
      // Legacy alt text is preserved but no longer edited; answers are authoritative.
      editQuestion.name = prompt + " · ";
      bool first = true;
      if (!editQuestion.answers.empty()) {
        for (const auto& id : editQuestion.answers.front()) {
          for (const auto& block : editQuestion.blocks) {
            if (block.id != id) continue;
            if (!first) editQuestion.name += " ";
            first = false;
            editQuestion.name += block.text;
          }
        }
      }
      if (questionIsNew) { course->questions.push_back(editQuestion); questionIsNew = false; }
      else {
        for (auto& question : course->questions) {
          if (question.id == editQuestion.id) question = editQuestion;
        }
      }
      if (!persist()) return;
      showToast("词块组句已保存");
      screen = Screen::Course;
      return;
    }
    if (trim(tokenRenderItems(sentenceTokenItems)).empty() && editQuestion.image.empty()) {
      showToast("请填写句子（可直接输入文字）或添加题目图片"); return;
    }
    for (int i = 0; i < 4; ++i) {
      if (!optionFilled(i, questionOptions[i])) {
        showToast("每个选项至少填写文字或附图");
        return;
      }
    }
    if (questionCorrectIndex < 0 || questionCorrectIndex > 3) {
      showToast("请选择一个正确答案");
      return;
    }
    if (!editQuestion.audio.empty()) {
      fs::path path = audioAbsolute(editQuestion.audio);
      if (path.empty() || !fs::exists(path)) {
        showToast("音频文件缺失，请重录或移除");
        return;
      }
      if (editQuestion.audioStart < 0 || editQuestion.audioEnd <= editQuestion.audioStart ||
          editQuestion.audioEnd > editQuestion.audioDuration ||
          editQuestion.audioEnd - editQuestion.audioStart < 100) {
        showToast("音频裁剪区间无效（至少 100ms）");
        return;
      }
    }
    editQuestion.type = "translation_choice";
    editQuestion.parts.clear();
    for (const auto& segment : editQuestion.segments) {
      if (segment.kind == "word") editQuestion.parts.push_back(segment.vocabId);
    }
    editQuestion.sentence = questionSentence(editQuestion);
    editQuestion.audioStart = std::max(0LL, editQuestion.audioStart);
    editQuestion.audioEnd = std::max(editQuestion.audioStart,
                                     std::min(editQuestion.audioEnd,
                                              editQuestion.audioDuration));
    editQuestion.options.clear();
    for (int i = 0; i < 4; ++i) {
      editQuestion.options.push_back(trim(std::string(questionOptions[i])));
    }
    while (editQuestion.optionItems.size() < 4) editQuestion.optionItems.push_back({});
    for (int i = 0; i < 4; ++i) {
      std::string mirrored = optionMirror(editQuestion.optionItems[i]);
      if (mirrored != editQuestion.options[i]) {
        const std::string image = optionImageFor(i);
        editQuestion.optionItems[i].clear();
        QuestionOptionItem textItem;
        textItem.kind = "text";
        textItem.image = image;
        textItem.text = editQuestion.options[i];
        editQuestion.optionItems[i].push_back(textItem);
      }
    }
    {
      bool hasVocabItem = false;
      for (const auto& group : editQuestion.optionItems) {
        for (const auto& item : group) {
          if (item.kind == "vocab") hasVocabItem = true;
        }
      }
      if (!hasVocabItem && !hasAnyOptionImage()) editQuestion.optionItems.clear();
    }
    editQuestion.correctIndex = questionCorrectIndex;
    editQuestion.sentence = questionSentence(editQuestion);
    editQuestion.name = editQuestion.sentence;
    if (editQuestion.name.empty()) editQuestion.name = editQuestion.options[0];
    if (editQuestion.name.empty()) editQuestion.name = "未命名题目";
    if (questionIsNew) {
      course->questions.push_back(editQuestion);
      questionIsNew = false;
    } else {
      for (auto& question : course->questions) {
        if (question.id == editQuestion.id) question = editQuestion;
      }
    }
    if (!persist()) return;
    showToast("题目已保存");
    screen = Screen::Course;
    if (vocabulary) vocabulary->load();
  }

  void openQuestionPicker() {
    if (!vocabulary) loadVocabularyData();
    pickerForQuestion = true;
    pickerForChoiceOption = false;
    pickerForMatchSide = false;
    pickerSelected = editQuestion.parts;
    pickerForId.clear();
    std::snprintf(pickerSearch, sizeof(pickerSearch), "%s", "");
    pickerOpen = true;
  }

  void openAnswerDialog(int index) {
    answerEditIndex = index;
    answerDraft.clear();
    if (index >= 0 && index < static_cast<int>(editQuestion.answers.size())) {
      answerDraft = editQuestion.answers[index];
    }
    answerDialogOpen = true;
  }

  void renderAnswerDialog() {
    if (!answerDialogOpen) return;
    ImGui::SetNextWindowSize(ImVec2(620, 480), ImGuiCond_Appearing);
    if (ImGui::Begin("编辑答案", &answerDialogOpen, ImGuiWindowFlags_NoCollapse)) {
      ImGui::TextUnformatted("词块池（点击加入答案尾部）");
      for (const auto& block : editQuestion.blocks) {
        bool selected = std::find(answerDraft.begin(), answerDraft.end(), block.id) != answerDraft.end();
        ImGui::PushID(block.id.c_str());
        if (ImGui::Checkbox(block.text.c_str(), &selected)) {
          if (selected) {
            if (std::find(answerDraft.begin(), answerDraft.end(), block.id) == answerDraft.end()) {
              answerDraft.push_back(block.id);
            }
          } else {
            answerDraft.erase(std::remove(answerDraft.begin(), answerDraft.end(), block.id),
                              answerDraft.end());
          }
        }
        ImGui::PopID();
      }
      ImGui::Separator();
      ImGui::TextUnformatted("已选顺序");
      for (std::size_t i = 0; i < answerDraft.size(); ++i) {
        std::string text;
        for (const auto& block : editQuestion.blocks) {
          if (block.id == answerDraft[i]) text = block.text;
        }
        ImGui::PushID(static_cast<int>(i) + 5000);
        ImGui::Text("%zu. %s", i + 1, text.c_str());
        ImGui::SameLine(360);
        if (ImGui::Button("↑", ImVec2(28, 24)) && i > 0) std::swap(answerDraft[i], answerDraft[i - 1]);
        ImGui::SameLine();
        if (ImGui::Button("↓", ImVec2(28, 24)) && i + 1 < answerDraft.size()) {
          std::swap(answerDraft[i], answerDraft[i + 1]);
        }
        ImGui::SameLine();
        if (ImGui::Button("×", ImVec2(28, 24))) {
          answerDraft.erase(answerDraft.begin() + i);
          ImGui::PopID();
          break;
        }
        ImGui::PopID();
      }
      ImGui::Spacing();
      if (ImGui::Button("保存答案", ImVec2(120, 32))) {
        if (answerDraft.size() < 2) {
          showToast("每个答案至少 2 个词块");
        } else {
          if (answerEditIndex >= 0) editQuestion.answers[answerEditIndex] = answerDraft;
          else editQuestion.answers.push_back(answerDraft);
          questionDirty = true;
          answerDialogOpen = false;
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("取消", ImVec2(90, 32))) answerDialogOpen = false;
    }
    ImGui::End();
  }

  static bool utf8PunctAt(const std::string& text, bool front) {
    if (text.empty()) return false;
    auto asciiPunct = [](unsigned char c) { return std::ispunct(c) != 0; };
    static const char* marks[] = {"，", "。", "、", "？", "！", "；", "：", "“", "”",
                                  "（", "）", "…", "—", "·", "《", "》"};
    if (front) {
      if (asciiPunct(static_cast<unsigned char>(text.front()))) return true;
      for (const char* mark : marks) {
        if (text.rfind(mark, 0) == 0) return true;
      }
      return false;
    }
    if (asciiPunct(static_cast<unsigned char>(text.back()))) return true;
    for (const char* mark : marks) {
      const std::size_t length = std::strlen(mark);
      if (text.size() >= length && text.compare(text.size() - length, length, mark) == 0) {
        return true;
      }
    }
    return false;
  }

  std::string optionMirror(const std::vector<QuestionOptionItem>& items) {
    std::string text;
    for (const auto& item : items) {
      std::string value = item.text;
      if (item.kind == "vocab" && vocabulary) {
        for (const auto& entry : vocabulary->entries) {
          if (entry.id != item.vocabId) continue;
          if (entry.type == "image") {
            if (!entry.codes.empty()) value = entry.codes.front();
            else if (!entry.meanings.empty()) value = entry.meanings.front();
            else value = "〔图片〕";
          } else {
            value = displayName(entry, vocabulary->entries);
          }
          break;
        }
      }
      if (!text.empty() && !value.empty() &&
          !std::isspace(static_cast<unsigned char>(text.back())) &&
          !std::isspace(static_cast<unsigned char>(value.front())) &&
          !utf8PunctAt(text, false) && !utf8PunctAt(value, true)) {
        text += ' ';
      }
      text += value;
    }
    return text;
  }

  static std::size_t utf8CharLength(unsigned char c) {
    if ((c & 0x80) == 0) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
  }

  const VocabEntry* matchPassageToken(std::string token) {
    if (!vocabulary) return nullptr;
    auto trimBoundaries = [&] {
      bool changed = true;
      while (changed) {
        changed = false;
        while (!token.empty() &&
               (std::isspace(static_cast<unsigned char>(token.front())) ||
                utf8PunctAt(token, true))) {
          token.erase(0, utf8CharLength(static_cast<unsigned char>(token.front())));
          changed = true;
        }
        while (!token.empty() &&
               (std::isspace(static_cast<unsigned char>(token.back())) ||
                utf8PunctAt(token, false))) {
          std::size_t i = token.size();
          while (i > 0 && (static_cast<unsigned char>(token[i - 1]) & 0xC0) == 0x80) --i;
          if (i > 0) --i;
          token.erase(i);
          changed = true;
        }
      }
    };
    trimBoundaries();
    if (token.empty()) return nullptr;
    auto iequals = [](const std::string& a, const std::string& b) {
      if (a.size() != b.size()) return false;
      for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
          return false;
        }
      }
      return true;
    };
    for (const auto& entry : vocabulary->entries) {
      if (iequals(displayName(entry, vocabulary->entries), token) ||
          iequals(entry.text, token)) {
        return &entry;
      }
      for (const auto& code : entry.codes) {
        if (iequals(code, token)) return &entry;
      }
    }
    return nullptr;
  }

  std::string vocabWordMirror(const VocabEntry& entry) {
    if (entry.type == "image") {
      if (!entry.codes.empty()) return entry.codes.front();
      if (!entry.meanings.empty()) return entry.meanings.front();
      return "〔图片〕";
    }
    return vocabulary ? displayName(entry, vocabulary->entries) : entry.id;
  }

  void drawChoiceOptions(const Question& question) {
    ImGui::TextDisabled("选项（选择后确认）");
    for (std::size_t i = 0; i < std::max(question.options.size(), question.optionItems.size()); ++i) {
      ImGui::PushID(static_cast<int>(i) + 300);
      const bool selected = learningSelected == static_cast<int>(i);
      const bool correct = learningAnswered && static_cast<int>(i) == question.correctIndex;
      const bool structured = i < question.optionItems.size() && !question.optionItems[i].empty();
      auto select = [&] {
        if (!learningAnswered) {
          learningSelected = static_cast<int>(i);
          learningHintId.clear();
          stopAudioPlayback();
        }
      };
      if (structured) {
        if (drawStructuredOptionRow(question.optionItems[i], static_cast<int>(i), selected,
                                    correct)) {
          select();
        }
      } else {
        if (correct) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.94f, 0.84f, 1));
        else if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.91f, 1, 1));
        const std::string fallback = i < question.options.size() ? question.options[i] : "";
        if (ImGui::Button((std::to_string(i + 1) + ". " + fallback).c_str(),
                          ImVec2(-1, 42))) {
          select();
        }
        if (correct || selected) ImGui::PopStyleColor();
      }
      ImGui::PopID();
    }
  }

  void drawChoiceConfirm(Course* course, Question* question) {
    if (learningSelected < 0) return;
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 58);
    const bool last = course->questions.empty() ||
                      course->questions.back().id == question->id;
    const std::string label = learningAnswered ? (last ? "完成" : "下一题") : "确认答案";
    if (ImGui::Button((label + "##learn_confirm").c_str(), ImVec2(-1, 42))) {
      learningHintId.clear();
      stopAudioPlayback();
      if (learningAnswered) {
        if (last) {
          finishLearning();
        } else {
          for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
            if (course->questions[i].id == question->id) {
              learningQuestionId = course->questions[i + 1].id;
              break;
            }
          }
          learningSelected = -1;
          learningAnswered = false;
        }
      } else if (learningSelected == question->correctIndex) {
        learningAnswered = true;
        if (last) showToast("回答正确，本课完成");
      } else {
        learningWrongExplain = true;
        showToast("回答错误，请重新选择");
      }
    }
  }

  bool drawStructuredOptionRow(const std::vector<QuestionOptionItem>& items, int index,
                               bool selected, bool correct) {
    std::string optionImage;
    for (const auto& item : items) {
      if (!item.image.empty()) { optionImage = item.image; break; }
    }
    bool imageClicked = false;
    if (!optionImage.empty()) {
      SDL_Texture* texture = textureForImage(
          renderer, currentProjectDirectory() / pathFromUtf8(optionImage), imageTextures);
      if (texture) {
        int width = 0;
        int height = 0;
        SDL_QueryTexture(texture, nullptr, nullptr, &width, &height);
        const float maxH = 150.0f;
        const float scale = height > 0 ? std::min(1.0f, maxH / static_cast<float>(height)) : 1.0f;
        ImVec2 imageSize(static_cast<float>(width) * scale, static_cast<float>(height) * scale);
        imageSize.x = std::min(imageSize.x, ImGui::GetWindowWidth() - 32.0f);
        imageSize.y = std::min(imageSize.y, 150.0f);
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - imageSize.x) * 0.5f);
        ImGui::Image(reinterpret_cast<ImTextureID>(texture), imageSize);
        imageClicked = ImGui::IsItemClicked();
        ImGui::Spacing();
      } else {
        ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔选项图片缺失〕");
      }
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##structured_row", ImVec2(-1, 46));
    const bool clicked = imageClicked || ImGui::IsItemClicked();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 bg = ImGui::GetColorU32(correct ? ImVec4(0.8f, 0.94f, 0.82f, 1)
                                         : selected ? ImVec4(0.85f, 0.91f, 1, 1)
                                                    : ImVec4(0.96f, 0.97f, 0.99f, 1));
    draw->AddRectFilled(pos, ImVec2(pos.x + ImGui::GetContentRegionAvail().x, pos.y + 46), bg, 8);
    char number[8];
    std::snprintf(number, sizeof(number), "%d. ", index + 1);
    draw->AddText(ImVec2(pos.x + 10, pos.y + 14), ImGui::GetColorU32(ImGuiCol_Text), number);
    float x = pos.x + 42;
    for (const auto& item : items) {
      if (item.kind == "vocab" && vocabulary) {
        const VocabEntry* entry = nullptr;
        for (const auto& candidate : vocabulary->entries) {
          if (candidate.id == item.vocabId) { entry = &candidate; break; }
        }
        if (entry && entry->type == "image") {
          SDL_Texture* texture = textureForImage(
              renderer, currentProjectDirectory() / pathFromUtf8(entry->image), imageTextures);
          if (texture) {
            draw->AddImage(reinterpret_cast<ImTextureID>(texture), ImVec2(x, pos.y + 10),
                           ImVec2(x + 26, pos.y + 36));
            x += 32;
          } else {
            draw->AddText(ImVec2(x, pos.y + 14), ImGui::GetColorU32(ImGuiCol_Text), "〔图片缺失〕");
            x += ImGui::CalcTextSize("〔图片缺失〕").x + 6;
          }
        } else if (entry) {
          const std::string text = displayName(*entry, vocabulary->entries);
          draw->AddText(ImVec2(x, pos.y + 14), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
          x += ImGui::CalcTextSize(text.c_str()).x + 6;
        }
      } else if (!item.text.empty()) {
        draw->AddText(ImVec2(x, pos.y + 14), ImGui::GetColorU32(ImGuiCol_Text), item.text.c_str());
        x += ImGui::CalcTextSize(item.text.c_str()).x + 6;
      }
    }
    return clicked;
  }

  bool drawMatchSideRow(const std::vector<QuestionOptionItem>& items,
                        const std::string& fallback, bool selected, bool correct) {
    bool hasVocab = false;
    for (const auto& item : items) {
      if (item.kind == "vocab") hasVocab = true;
    }
    if (!hasVocab) {
      if (correct) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.94f, 0.84f, 1));
      else if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.91f, 1, 1));
      const bool clicked = ImGui::Button(fallback.c_str(), ImVec2(-1, 42));
      if (correct || selected) ImGui::PopStyleColor();
      return clicked;
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##match_side_row", ImVec2(-1, 42));
    const bool clicked = ImGui::IsItemClicked();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 bg = ImGui::GetColorU32(correct ? ImVec4(0.82f, 0.94f, 0.84f, 1)
                                         : selected ? ImVec4(0.85f, 0.91f, 1, 1)
                                                    : ImVec4(0.96f, 0.97f, 0.99f, 1));
    draw->AddRectFilled(pos, ImVec2(pos.x + ImGui::GetContentRegionAvail().x, pos.y + 42), bg, 6);
    float x = pos.x + 8;
    for (const auto& item : items) {
      if (item.kind == "vocab" && vocabulary) {
        const VocabEntry* entry = nullptr;
        for (const auto& candidate : vocabulary->entries) {
          if (candidate.id == item.vocabId) { entry = &candidate; break; }
        }
        if (entry && entry->type == "image") {
          SDL_Texture* texture = textureForImage(
              renderer, currentProjectDirectory() / pathFromUtf8(entry->image), imageTextures);
          if (texture) {
            draw->AddImage(reinterpret_cast<ImTextureID>(texture), ImVec2(x, pos.y + 9),
                           ImVec2(x + 24, pos.y + 33));
            x += 30;
          }
        } else if (entry) {
          const std::string text = displayName(*entry, vocabulary->entries);
          draw->AddText(ImVec2(x, pos.y + 13), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
          x += ImGui::CalcTextSize(text.c_str()).x + 6;
        }
      } else if (!item.text.empty()) {
        draw->AddText(ImVec2(x, pos.y + 13), ImGui::GetColorU32(ImGuiCol_Text), item.text.c_str());
        x += ImGui::CalcTextSize(item.text.c_str()).x + 6;
      }
    }
    return clicked;
  }

  static bool validTokenCode(const std::string& raw) {
    const std::string code = trimCopy(raw);
    return code.empty() || (code.find('#') == std::string::npos &&
                            code.find('<') == std::string::npos &&
                            code.find('>') == std::string::npos);
  }

  const VocabEntry* vocabByTokenCode(const std::string& raw) const {
    if (!vocabulary) return nullptr;
    const std::string code = trimCopy(raw);
    if (code.empty()) return nullptr;
    const VocabEntry* exact = nullptr;
    for (const auto& entry : vocabulary->entries) {
      for (const auto& candidate : entry.codes) {
        if (trimCopy(candidate) == code) {
          if (exact && exact->id != entry.id) return nullptr;
          exact = &entry;
        }
      }
    }
    if (exact) return exact;
    std::string lower = code;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& entry : vocabulary->entries) {
      for (const auto& candidate : entry.codes) {
        std::string value = trimCopy(candidate);
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (value == lower) {
          if (exact && exact->id != entry.id) return nullptr;
          exact = &entry;
        }
      }
    }
    return exact;
  }

  std::string tokenCodeForItem(const QuestionOptionItem& item) const {
    if (!vocabulary) return "";
    const VocabEntry* entry = nullptr;
    for (const auto& candidate : vocabulary->entries) {
      if (candidate.id == item.vocabId) { entry = &candidate; break; }
    }
    if (!entry || entry->codes.empty()) return "";
    return trimCopy(entry->codes.front());
  }

  std::string tokenTextFromItems(const std::vector<QuestionOptionItem>& items) const {
    std::string out;
    for (const auto& item : items) {
      if (item.kind == "vocab") {
        std::string code = tokenCodeForItem(item);
        if (code.empty() || !validTokenCode(code)) code = item.vocabId;
        out += "#<" + code + ">";
      } else {
        out += item.text;
      }
    }
    return out;
  }

  struct TokenParse {
    std::vector<QuestionOptionItem> items;
    std::string error;
    std::string rendered;
    bool ok() const { return error.empty(); }
  };

  TokenParse parseTokenText(const std::string& text) const {
    TokenParse result;
    std::string plain;
    auto appendPlain = [&]() {
      if (plain.empty()) return;
      if (!result.items.empty() && result.items.back().kind != "vocab") {
        result.items.back().text += plain;
      } else {
        QuestionOptionItem item;
        item.kind = "text";
        item.text = plain;
        result.items.push_back(item);
      }
      plain.clear();
    };
    std::size_t i = 0;
    while (i < text.size()) {
      if (text[i] != '#') { plain += text[i++]; continue; }
      std::size_t j = i + 1;
      while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
      if (j >= text.size() || text[j] != '<') { plain += text[i++]; continue; }
      const std::size_t close = text.find('>', j + 1);
      if (close == std::string::npos) {
        result.error = "词汇 token 未闭合：缺少 >";
        result.rendered = text;
        return result;
      }
      const std::string rawCode = text.substr(j + 1, close - j - 1);
      if (rawCode.find('<') != std::string::npos || rawCode.find('#') != std::string::npos) {
        result.error = "词汇 token 内含非法字符：# 或 <";
        result.rendered = text;
        return result;
      }
      const std::string code = trimCopy(rawCode);
      if (code.empty()) {
        result.error = "词汇 token 的编码不能为空";
        result.rendered = text;
        return result;
      }
      const VocabEntry* entry = vocabByTokenCode(code);
      if (!entry) {
        result.error = "未知词汇编码：" + code;
        result.rendered = text;
        return result;
      }
      appendPlain();
      QuestionOptionItem item;
      item.kind = "vocab";
      item.vocabId = entry->id;
      result.items.push_back(item);
      i = close + 1;
    }
    appendPlain();
    result.rendered = tokenRenderItems(result.items);
    return result;
  }

  std::string tokenRenderItems(const std::vector<QuestionOptionItem>& items) const {
    std::string out;
    for (const auto& item : items) {
      if (item.kind == "vocab") {
        const VocabEntry* entry = nullptr;
        if (vocabulary) {
          for (const auto& candidate : vocabulary->entries) {
            if (candidate.id == item.vocabId) { entry = &candidate; break; }
          }
        }
        out += entry ? displayName(*entry, vocabulary->entries) : "〔词汇已删除〕";
      } else {
        out += item.text;
      }
    }
    return out;
  }

  std::vector<std::pair<int, int>> tokenRanges(const std::string& text) const {
    std::vector<std::pair<int, int>> ranges;
    std::size_t i = 0;
    while (i < text.size()) {
      if (text[i] != '#') { ++i; continue; }
      std::size_t j = i + 1;
      while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
      if (j >= text.size() || text[j] != '<') { ++i; continue; }
      const std::size_t close = text.find('>', j + 1);
      if (close == std::string::npos) break;
      ranges.push_back({static_cast<int>(i), static_cast<int>(close + 1)});
      i = close + 1;
    }
    return ranges;
  }

  void applyTokenText(const std::string& key, std::vector<QuestionOptionItem>& items,
                      char* mirror, std::size_t mirrorSize, bool preserveImages) {
    const auto found = tokenTexts.find(key);
    if (found == tokenTexts.end()) return;
    std::string image;
    if (preserveImages) {
      for (const auto& item : items) {
        if (!item.image.empty()) { image = item.image; break; }
      }
    }
    TokenParse parsed = parseTokenText(found->second);
    if (!parsed.ok()) {
      tokenErrors[key] = parsed.error;
      return;
    }
    tokenErrors.erase(key);
    items = parsed.items;
    if (preserveImages && !image.empty() && !items.empty()) {
      bool assigned = false;
      for (auto& item : items) {
        if (item.kind != "vocab") { item.image = image; assigned = true; break; }
      }
      if (!assigned) items.front().image = image;
    }
    if (mirror && mirrorSize > 0) {
      std::snprintf(mirror, mirrorSize, "%s", parsed.rendered.c_str());
    }
  }

  void drawTokenPreview(const std::vector<QuestionOptionItem>& items) {
    ImGui::TextColored(ImVec4(0.45f, 0.5f, 0.58f, 1), "预览：");
    ImGui::SameLine(0.0f, 0.0f);
    if (items.empty()) {
      ImGui::TextDisabled("（空）");
      return;
    }
    bool first = true;
    for (const auto& item : items) {
      if (!first) ImGui::SameLine(0.0f, 0.0f);
      first = false;
      if (item.kind == "vocab") {
        const VocabEntry* entry = vocabulary ? vocabulary->find(item.vocabId) : nullptr;
        if (!entry) {
          ImGui::TextUnformatted("〔词汇已删除〕");
        } else if (entry->type == "image") {
          SDL_Texture* texture = textureForImage(
              renderer, currentProjectDirectory() / pathFromUtf8(entry->image), imageTextures);
          if (!texture) {
            ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔手写文字图片缺失〕");
          } else {
            const float h = 22.0f;
            const float w = std::max(h, h * static_cast<float>(std::max(1, entry->imageWidth)) /
                                            static_cast<float>(std::max(1, entry->imageHeight)));
            ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(w, h));
          }
        } else {
          ImGui::TextUnformatted(displayName(*entry, vocabulary->entries).c_str());
        }
      } else {
        ImGui::TextUnformatted(item.text.c_str());
      }
    }
  }

  void drawTokenField(const std::string& key, std::vector<QuestionOptionItem>& items,
                      char* mirror, std::size_t mirrorSize, bool preserveImages = true) {
    if (items.empty() && mirror && mirror[0] != '\0') {
      QuestionOptionItem item;
      item.kind = "text";
      item.text = mirror;
      items.push_back(item);
    }
    if (tokenTexts.find(key) == tokenTexts.end()) {
      tokenTexts[key] = tokenTextFromItems(items);
    }
    std::string& text = tokenTexts[key];
    char buffer[4096];
    std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
    const std::string inputId = "##token_" + key;
    int logicalLines = 1;
    std::size_t lineStart = 0;
    const float availWidth = std::max(80.0f, ImGui::GetContentRegionAvail().x - 16.0f);
    while (lineStart <= text.size()) {
      const std::size_t newline = text.find('\n', lineStart);
      const std::string line = text.substr(lineStart, newline == std::string::npos
          ? std::string::npos : newline - lineStart);
      const float width = ImGui::CalcTextSize(line.c_str()).x;
      logicalLines += static_cast<int>(std::max(0.0f, width - 1.0f) / availWidth);
      if (newline == std::string::npos) break;
      lineStart = newline + 1;
    }
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().FramePadding.y * 2;
    const float inputHeight = std::max(lineHeight * 2.0f, lineHeight * std::max(1, logicalLines));
    ImGui::SetNextItemWidth(-1);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    const bool changed = ImGui::InputTextMultiline(inputId.c_str(), buffer, sizeof(buffer),
        ImVec2(-1, inputHeight), ImGuiInputTextFlags_NoHorizontalScroll);
    ImGui::PopStyleColor();
    const ImGuiID itemId = ImGui::GetItemID();
    const ImVec2 fieldMin = ImGui::GetItemRectMin();
    const ImVec2 fieldMax = ImGui::GetItemRectMax();
    if (changed) {
      text = buffer;
      applyTokenText(key, items, mirror, mirrorSize, preserveImages);
      if (key == "sentence") sentenceTouched = true;
      questionDirty = true;
    }
    if (ImGuiInputTextState* state = ImGui::GetInputTextState(itemId)) {
      tokenCursors[key] = state->GetCursorPos();
    }
    {
      const auto ranges = tokenRanges(text);
      const ImVec2 pad = ImGui::GetStyle().FramePadding;
      const float maxX = fieldMax.x - pad.x;
      float x = fieldMin.x + pad.x;
      float y = fieldMin.y + pad.y;
      const float lineH = ImGui::GetTextLineHeight();
      const ImU32 normal = ImGui::GetColorU32(ImGuiCol_Text);
      const ImU32 accent = IM_COL32(47, 111, 235, 255);
      struct PreviewColor { int start; int end; ImU32 color; };
      std::vector<PreviewColor> previewColors;
      auto hexColor = [](const std::string& hex) -> ImU32 {
        if (hex.size() != 6 && hex.size() != 8) return 0;
        unsigned long value = std::strtoul(hex.c_str(), nullptr, 16);
        return hex.size() == 8
            ? IM_COL32((value >> 16) & 255, (value >> 8) & 255, value & 255,
                       (value >> 24) & 255)
            : IM_COL32((value >> 16) & 255, (value >> 8) & 255, value & 255, 255);
      };
      auto collectColor = [&](std::size_t marker, std::size_t prefixLen) {
        std::size_t start = marker + prefixLen;
        std::size_t end = text.find('#', start);
        if (end == std::string::npos) return;
        ImU32 value = hexColor(text.substr(start, end - start));
        if (value) previewColors.push_back({static_cast<int>(start),
                                            static_cast<int>(end), value});
      };
      for (const char* prefix : {"#<color#", "#<underline#", "#<block#"}) {
        std::size_t marker = 0;
        while ((marker = text.find(prefix, marker)) != std::string::npos) {
          collectColor(marker, std::strlen(prefix));
          if (std::strcmp(prefix, "#<block#") == 0) {
            std::size_t firstEnd = text.find('#', marker + std::strlen(prefix));
            if (firstEnd != std::string::npos && firstEnd + 1 < text.size()) {
              collectColor(firstEnd, 1);
            }
          }
          marker += std::strlen(prefix);
        }
      }
      std::size_t index = 0;
      while (index < text.size()) {
        unsigned char lead = static_cast<unsigned char>(text[index]);
        std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : 4;
        length = std::min(length, text.size() - index);
        const std::string glyph = text.substr(index, length);
        if (glyph == "\n") { x = fieldMin.x + pad.x; y += lineH; index += length; continue; }
        const float width = ImGui::CalcTextSize(glyph.c_str()).x;
        if (x + width > maxX && x > fieldMin.x + pad.x) {
          x = fieldMin.x + pad.x;
          y += lineH;
        }
        bool highlighted = false;
        for (const auto& range : ranges) {
          if (static_cast<int>(index) >= range.first && static_cast<int>(index) < range.second) {
            highlighted = true; break;
          }
        }
        ImGui::GetWindowDrawList()->AddText(ImVec2(x, y), highlighted ? accent : normal,
                                            glyph.c_str());
        for (const auto& preview : previewColors) {
          if (static_cast<int>(index) == preview.start) {
            ImGui::GetWindowDrawList()->AddLine(ImVec2(x, y + lineH - 1),
                ImVec2(x + width * static_cast<float>(preview.end - preview.start),
                       y + lineH - 1), preview.color, 1.5f);
            break;
          }
        }
        x += width;
        index += length;
      }
    }
    const auto errorIt = tokenErrors.find(key);
    if (errorIt != tokenErrors.end()) {
      ImGui::TextColored(ImVec4(0.8f, 0.25f, 0.1f, 1), "⚠ %s", errorIt->second.c_str());
    } else {
      drawTokenPreview(items);
    }
  }

  void insertSelectedTokens(const std::string& key, const std::vector<std::string>& ids,
                            std::vector<QuestionOptionItem>& items, char* mirror,
                            std::size_t mirrorSize, bool preserveImages = true) {
    if (ids.empty()) return;
    std::string addition;
    for (const auto& id : ids) {
      const VocabEntry* entry = vocabulary ? vocabulary->find(id) : nullptr;
      if (!entry) continue;
      if (entry->codes.empty() || !validTokenCode(entry->codes.front()) ||
          trimCopy(entry->codes.front()).empty()) {
        showToast("词汇「" + displayName(*entry, vocabulary->entries) +
                  "」缺少可用于 token 的合法编码");
        continue;
      }
      if (!addition.empty()) addition += ' ';
      addition += "#<" + trimCopy(entry->codes.front()) + ">";
    }
    if (addition.empty()) return;
    if (key == "sentence") sentenceTouched = true;
    auto& text = tokenTexts[key];
    if (text.empty() && !items.empty()) text = tokenTextFromItems(items);
    int cursor = tokenCursors[key];
    if (cursor < 0 || cursor > static_cast<int>(text.size())) cursor = static_cast<int>(text.size());
    std::string insert = addition;
    if (cursor > 0 && !std::isspace(static_cast<unsigned char>(text[cursor - 1])) &&
        text[cursor - 1] != '(' && text[cursor - 1] != '（') {
      insert = " " + insert;
    }
    text = text.substr(0, cursor) + insert + text.substr(cursor);
    tokenCursors[key] = static_cast<int>(cursor + insert.size());
    applyTokenText(key, items, mirror, mirrorSize, preserveImages);
    questionDirty = true;
  }

  void syncSentenceFromTokenItems() {
    if (!sentenceTouched) return;
    if (tokenErrors.find("sentence") != tokenErrors.end()) return;
    editQuestion.segments.clear();
    editQuestion.parts.clear();
    for (const auto& item : sentenceTokenItems) {
      if (item.kind == "vocab") {
        QuestionSegment segment;
        segment.kind = "word";
        segment.vocabId = item.vocabId;
        editQuestion.segments.push_back(segment);
        editQuestion.parts.push_back(item.vocabId);
      } else if (!item.text.empty()) {
        // Preserve whitespace-only segments so consecutive spaces survive save/reload.
        QuestionSegment segment;
        segment.kind = "punct";
        segment.text = item.text;
        editQuestion.segments.push_back(segment);
      }
    }
    editQuestion.sentence = tokenRenderItems(sentenceTokenItems);
  }

  void insertTextIntoTokenField(const std::string& key, const std::string& value,
                                std::vector<QuestionOptionItem>& items, char* mirror,
                                std::size_t mirrorSize, bool preserveImages = false) {
    if (value.empty()) return;
    if (key == "sentence") sentenceTouched = true;
    auto& text = tokenTexts[key];
    if (text.empty() && !items.empty()) text = tokenTextFromItems(items);
    int cursor = tokenCursors[key];
    if (cursor < 0 || cursor > static_cast<int>(text.size())) cursor = static_cast<int>(text.size());
    text = text.substr(0, cursor) + value + text.substr(cursor);
    tokenCursors[key] = static_cast<int>(cursor + value.size());
    applyTokenText(key, items, mirror, mirrorSize, preserveImages);
    questionDirty = true;
  }

  bool hasTokenErrors() const {
    for (const auto& entry : tokenErrors) {
      if (!entry.second.empty()) return true;
    }
    return false;
  }

  std::string firstTokenError() const {
    for (const auto& entry : tokenErrors) {
      if (!entry.second.empty()) return entry.second;
    }
    return "";
  }

  void drawOptionItemsEditor(std::vector<QuestionOptionItem>& items, char* mirror,
                             std::size_t mirrorSize) {
    for (std::size_t j = 0; j < items.size(); ++j) {
      ImGui::PushID(static_cast<int>(j) + 9800);
      if (items[j].kind == "vocab") {
        const VocabEntry* entry = nullptr;
        if (vocabulary) {
          for (const auto& candidate : vocabulary->entries) {
            if (candidate.id == items[j].vocabId) { entry = &candidate; break; }
          }
        }
        if (entry && entry->type == "image") {
          SDL_Texture* texture = textureForImage(
              renderer, currentProjectDirectory() / pathFromUtf8(entry->image), imageTextures);
          if (texture) {
            ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(26, 26));
          } else {
            ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失〕");
          }
        } else if (entry) {
          ImGui::TextUnformatted(displayName(*entry, vocabulary->entries).c_str());
        } else {
          ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔词汇已删除〕");
        }
      } else {
        char buffer[512];
        std::snprintf(buffer, sizeof(buffer), "%s", items[j].text.c_str());
        if (drawAutoMultiline("##fragment", buffer, sizeof(buffer), 1)) {
          items[j].text = buffer;
          const std::string mirrored = optionMirror(items);
          std::snprintf(mirror, mirrorSize, "%s", mirrored.c_str());
          questionDirty = true;
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("×##opt_item_del", ImVec2(24, 22))) {
        items.erase(items.begin() + j);
        const std::string mirrored = optionMirror(items);
        std::snprintf(mirror, mirrorSize, "%s", mirrored.c_str());
        questionDirty = true;
        ImGui::PopID();
        break;
      }
      ImGui::PopID();
      ImGui::SameLine();
    }
    if (ImGui::Button("＋文本##opt_add_text", ImVec2(78, 22))) {
      QuestionOptionItem item;
      item.kind = "text";
      items.push_back(item);
      questionDirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("标点##opt_punct", ImVec2(58, 22))) ImGui::OpenPopup("##opt_punct_menu");
    if (ImGui::BeginPopup("##opt_punct_menu")) {
      static const char* marks[] = {"，", "。", "、", "？", "！", "；", "：",
                                    "“", "”", "（", "）", "…", "—", "/"};
      for (const char* mark : marks) {
        if (ImGui::MenuItem(mark)) {
          QuestionOptionItem item;
          item.kind = "text";
          item.text = mark;
          items.push_back(item);
          const std::string mirrored = optionMirror(items);
          std::snprintf(mirror, mirrorSize, "%s", mirrored.c_str());
          questionDirty = true;
        }
      }
      ImGui::EndPopup();
    }
    ImGui::NewLine();
  }

  void drawOptionImageEditor(int index) {
    const std::string path = optionImageFor(index);
    if (!path.empty()) {
      SDL_Texture* texture = textureForImage(
          renderer, imageAbsolute(path), imageTextures);
      if (texture) {
        ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(78, 58));
        ImGui::SameLine();
      } else {
        ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔选项图片缺失〕");
        ImGui::SameLine();
      }
    }
    if (ImGui::Button(path.empty() ? "附图##option_image" : "更换图##option_image",
                      ImVec2(80, 26))) {
      openOptionImagePicker(index);
    }
    if (!path.empty()) {
      ImGui::SameLine();
      if (ImGui::Button("移除图##option_image_clear", ImVec2(80, 26))) {
        clearOptionImage(index);
      }
    }
  }

  void drawQuestionImage(const Question& question) {
    if (question.image.empty()) return;
    SDL_Texture* texture = textureForImage(
        renderer, imageAbsolute(question.image), imageTextures);
    if (!texture) {
      ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔题目图片缺失〕");
      ImGui::Spacing();
      return;
    }
    int width = 0;
    int height = 0;
    if (SDL_QueryTexture(texture, nullptr, nullptr, &width, &height) != 0 ||
        width <= 0 || height <= 0) {
      ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔题目图片缺失〕");
      ImGui::Spacing();
      return;
    }
    const float maxH = 330.0f;
    const float maxW = std::max(80.0f, ImGui::GetWindowWidth() - 32.0f);
    float scale = std::min(1.0f, std::min(maxH / height, maxW / width));
    ImVec2 size(width * scale, height * scale);
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - size.x) * 0.5f);
    ImGui::Image(reinterpret_cast<ImTextureID>(texture), size);
    ImGui::Spacing();
  }

  void drawQuestionImageEditor() {
    ImGui::TextUnformatted("题目图片（全题型）");
    const std::string path = editQuestion.image;
    if (!path.empty()) {
      SDL_Texture* texture = textureForImage(renderer, imageAbsolute(path), imageTextures);
      if (texture) {
        ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(120, 78));
        ImGui::SameLine();
      } else {
        ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔题目图片缺失〕");
        ImGui::SameLine();
      }
    }
    if (ImGui::Button(path.empty() ? "附图##question_image" : "更换图##question_image",
                      ImVec2(90, 28))) {
      openQuestionImagePicker();
    }
    if (!path.empty()) {
      ImGui::SameLine();
      if (ImGui::Button("移除图##question_image_clear", ImVec2(90, 28))) {
        clearQuestionImage();
      }
    }
  }

  void setQuestionImage(const std::string& path) {
    editQuestion.image = path;
    questionDirty = true;
  }

  void clearQuestionImage() {
    editQuestion.image.clear();
    questionDirty = true;
  }

  void openQuestionImagePicker() {
    ensureCourseImagesLoaded();
    optionImagePickerForQuestion = true;
    optionImagePickerIndex = -1;
    optionImagePickerOpen = true;
  }

  void applyPickedImage(const std::string& file) {
    if (optionImagePickerForQuestion) setQuestionImage(file);
    else setOptionImage(optionImagePickerIndex, file);
    optionImagePickerOpen = false;
    optionImagePickerIndex = -1;
    optionImagePickerForQuestion = false;
    optionImageImportPending = false;
  }

  void drawOptionImagePicker() {
    if (!optionImagePickerOpen) return;
    ensureCourseImagesLoaded();
    ImGui::SetNextWindowSize(ImVec2(680, 560), ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 680) * 0.5f,
                                   (ImGui::GetIO().DisplaySize.y - 560) * 0.5f),
                            ImGuiCond_Always);
    bool open = true;
    if (!ImGui::Begin("选择课程题目图片##option_image_picker", &open,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
      ImGui::End();
      if (!open) optionImagePickerOpen = false;
      return;
    }
    Course* course = selectedCourse();
    ImGui::TextDisabled("%s · 只显示本课程题目图片", course ? course->name.c_str() : "");
    if (ImGui::Button("＋ 导入新图片##option_image_import", ImVec2(160, 32))) {
      optionImageImportPending = true;
      imageBrowserForEditor = false;
      openBrowser(BrowserMode::ImportImage);
    }
    ImGui::Separator();
    if (!courseImageStore) {
      ImGui::TextDisabled("课程图片资源不可用");
    } else {
      int shown = 0;
      for (const auto& image : courseImageStore->images) {
        ImGui::PushID(image.id.c_str());
        SDL_Texture* texture = textureForImage(
            renderer, courseImageStore->imagePath(image), imageTextures);
        if (texture) ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(56, 56));
        else ImGui::Dummy(ImVec2(56, 56));
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextUnformatted(image.name.c_str());
        ImGui::TextDisabled("%s", image.file.c_str());
        ImGui::EndGroup();
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 110);
        if (ImGui::Button("选择##option_image_select", ImVec2(90, 28))) {
          applyPickedImage(image.file);
        }
        ImGui::Separator();
        ImGui::PopID();
        ++shown;
      }
      for (const auto& file : courseImageStore->unregisteredFiles()) {
        fs::path relative = file.lexically_relative(currentProjectDirectory());
        std::string relativeText = relative.generic_string();
        ImGui::PushID(relativeText.c_str());
        SDL_Texture* texture = textureForImage(renderer, file, imageTextures);
        if (texture) ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(56, 56));
        else ImGui::Dummy(ImVec2(56, 56));
        ImGui::SameLine();
        ImGui::TextDisabled("%s", relativeText.c_str());
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 110);
        if (ImGui::Button("登记并选择##option_image_select_unregistered", ImVec2(120, 28))) {
          if (ImageEntry* registered = courseImageStore->registerFile(file)) {
            applyPickedImage(registered->file);
          }
        }
        ImGui::Separator();
        ImGui::PopID();
        ++shown;
      }
      if (shown == 0) ImGui::TextDisabled("本课程还没有题目图片，请导入。");
    }
    if (ImGui::Button("关闭##option_image_close", ImVec2(90, 30))) {
      optionImagePickerOpen = false;
      optionImagePickerIndex = -1;
      optionImagePickerForQuestion = false;
      optionImageImportPending = false;
      open = false;
    }
    ImGui::End();
    if (!open) {
      optionImagePickerOpen = false;
      optionImagePickerForQuestion = false;
      optionImageImportPending = false;
    }
  }

  void drawVocabHint() {
    if (learningHintId.empty() || !vocabulary) return;
    VocabEntry* entry = vocabulary->find(learningHintId);
    if (!entry) return;
    PosStore posStore(currentProjectDirectory());
  if (entry) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImVec2 pos(learningHintPos.x, learningHintPos.y + 4);
    pos.x = std::max(8.0f, std::min(pos.x, display.x - 330.0f));
    pos.y = std::max(8.0f, std::min(pos.y, display.y - 220.0f));
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(280, 0), ImVec2(320, 300));
    ImVec2 hintMin;
    ImVec2 hintMax;
    if (ImGui::Begin("##learn_floating_hint", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse)) {
      if (entry->type == "image") {
        SDL_Texture* texture = textureForImage(
            renderer, currentProjectDirectory() / pathFromUtf8(entry->image),
            imageTextures);
        if (texture) {
          ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(96, 48));
        } else {
          ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失〕");
        }
      }
      std::string hintTitle = entry->text;
      if (hintTitle.empty() && !entry->codes.empty()) hintTitle = entry->codes.front();
      if (hintTitle.empty() && !entry->meanings.empty()) hintTitle = entry->meanings.front();
      ImGui::TextUnformatted(("提示：" + hintTitle).c_str());
      ensureCourseVocabHintsLoaded();
      const auto overrideIt = courseVocabHints.find(learningHintId);
      const bool hasOverride = overrideIt != courseVocabHints.end() &&
                               !overrideIt->second.empty();
      if (hasOverride) {
        ImGui::TextColored(ImVec4(0.18f, 0.43f, 0.92f, 1), "本课程自定义提示");
        ImGui::TextWrapped("%s", overrideIt->second.c_str());
      } else {
        if (!entry->phonetics.empty()) {
          std::string phonetics;
          for (const auto& value : entry->phonetics) {
            if (!phonetics.empty()) phonetics += " / ";
            phonetics += value;
          }
          ImGui::TextDisabled("音标：%s", phonetics.c_str());
        } else if (!entry->phonetic.empty()) {
          ImGui::TextDisabled("音标：%s", entry->phonetic.c_str());
        }
        if (entry->posMeanings.empty()) {
          std::string meanings;
          for (const auto& value : entry->meanings) {
            if (!meanings.empty()) meanings += "、";
            meanings += value;
          }
          ImGui::TextWrapped("释义：%s", meanings.empty() ? "暂无释义" : meanings.c_str());
        } else {
          for (const auto& group : entry->posMeanings) {
            const PosEntry* posEntry = posStore.find(group.posId);
            std::string meanings;
            for (const auto& value : group.meanings) {
              if (!meanings.empty()) meanings += "、";
              meanings += value;
            }
            ImGui::TextWrapped("%s%s：%s", posEntry ? posEntry->name.c_str() : "未标注词性",
                               posEntry && !posEntry->code.empty()
                                   ? ("（" + posEntry->code + "）").c_str() : "",
                               meanings.c_str());
          }
        }
      }
      if (entry->audio.empty()) ImGui::TextDisabled("暂无示例发音");
      if (ImGui::Button("再听一次##learn_replay", ImVec2(-1, 28))) {
        playAudioFile(entry->audio, static_cast<int>(entry->audioStart),
                          static_cast<int>(entry->audioEnd));
      }
      if (ImGui::Button("关闭##learn_close", ImVec2(-1, 26))) {
        learningHintId.clear();
        stopAudioPlayback();
      }
      hintMin = ImGui::GetWindowPos();
      hintMax = ImVec2(hintMin.x + ImGui::GetWindowSize().x,
                       hintMin.y + ImGui::GetWindowSize().y);
    }
    ImGui::End();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool insideHint = mouse.x >= hintMin.x && mouse.x <= hintMax.x &&
                            mouse.y >= hintMin.y && mouse.y <= hintMax.y;
    if (!learningHintJustOpened && ImGui::IsMouseClicked(0) && !insideHint &&
        !ImGui::IsAnyItemHovered()) {
      learningHintId.clear();
      stopAudioPlayback();
    }
    learningHintJustOpened = false;
  }
  }

  void drawMatchItemsPreview(std::vector<QuestionOptionItem>& items, std::string& text,
                             const char* deleteId) {
    for (std::size_t j = 0; j < items.size(); ++j) {
      ImGui::PushID(static_cast<int>(j) + 9400);
      if (items[j].kind == "vocab") {
        const VocabEntry* entry = nullptr;
        if (vocabulary) {
          for (const auto& candidate : vocabulary->entries) {
            if (candidate.id == items[j].vocabId) { entry = &candidate; break; }
          }
        }
        if (entry && entry->type == "image") {
          SDL_Texture* texture = textureForImage(
              renderer, currentProjectDirectory() / pathFromUtf8(entry->image), imageTextures);
          if (texture) {
            ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(24, 24));
          } else {
            ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失〕");
          }
        } else if (entry) {
          ImGui::TextUnformatted(displayName(*entry, vocabulary->entries).c_str());
        }
      } else {
        ImGui::TextUnformatted(items[j].text.c_str());
      }
      ImGui::SameLine();
      if (ImGui::Button(deleteId, ImVec2(24, 22))) {
        items.erase(items.begin() + j);
        text = optionMirror(items);
        questionDirty = true;
        ImGui::PopID();
        break;
      }
      ImGui::PopID();
      ImGui::SameLine();
    }
  }

  bool drawBlockChip(const QuestionBlock& block, const char* id, bool green, bool fullWidth) {
    const VocabEntry* entry = nullptr;
    if (vocabulary && !block.vocabId.empty()) entry = vocabulary->find(block.vocabId);
    const bool isImage = entry && entry->type == "image";
    SDL_Texture* texture = isImage
        ? textureForImage(renderer, currentProjectDirectory() / pathFromUtf8(entry->image),
                          imageTextures)
        : nullptr;
    if (!isImage || !texture) {
      std::string label = block.text + "##" + id;
      if (green) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.94f, 0.84f, 1));
      const bool clicked = fullWidth ? ImGui::Button(label.c_str(), ImVec2(-1, 38))
                                     : ImGui::Button(label.c_str(), ImVec2(0, 36));
      if (green) ImGui::PopStyleColor();
      return clicked;
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = fullWidth
        ? ImGui::GetContentRegionAvail().x
        : ImGui::CalcTextSize(block.text.c_str()).x + 26 + 24;
    ImGui::InvisibleButton(id, ImVec2(width, 38));
    const bool clicked = ImGui::IsItemClicked();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 bg = green ? ImGui::GetColorU32(ImVec4(0.82f, 0.94f, 0.84f, 1))
                           : ImGui::GetColorU32(ImGuiCol_Button);
    draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + 38), bg, 6);
    draw->AddImage(reinterpret_cast<ImTextureID>(texture), ImVec2(pos.x + 8, pos.y + 6),
                   ImVec2(pos.x + 34, pos.y + 32));
    if (!block.text.empty()) {
      draw->AddText(ImVec2(pos.x + 42, pos.y + 11), ImGui::GetColorU32(ImGuiCol_Text),
                    block.text.c_str());
    }
    return clicked;
  }

  void openListenOptionPicker() {
    pickerForQuestion = false;
    pickerForBlocks = false;
    pickerForTypePrompt = false;
    pickerForListenAudio = false;
    pickerForChoiceOption = false;
    pickerForMatchSide = false;
    pickerSelected.clear();
    pickerOpen = true;
  }

  void openTypePromptPicker() {
    pickerForQuestion = false;
    pickerForBlocks = false;
    pickerForTypePrompt = true;
    pickerForChoiceOption = false;
    pickerForMatchSide = false;
    pickerSelected.clear();
    pickerOpen = true;
  }

  void openArrangeBlockPicker() {
    if (!vocabulary) loadVocabularyData();
    pickerForQuestion = false;
    pickerForBlocks = true;
    pickerForChoiceOption = false;
    pickerForMatchSide = false;
    pickerSelected.clear();
    for (const auto& block : editQuestion.blocks) {
      if (!block.vocabId.empty()) pickerSelected.push_back(block.vocabId);
    }
    std::snprintf(pickerSearch, sizeof(pickerSearch), "%s", "");
    pickerOpen = true;
  }

  void openPicker() {
    if (!vocabulary) loadVocabularyData();
    pickerForQuestion = false;
    pickerForChoiceOption = false;
    pickerForMatchSide = false;
    pickerSelected = editEntry.parts;
    pickerForId = editEntry.id;
    std::snprintf(pickerSearch, sizeof(pickerSearch), "%s", "");
    pickerOpen = true;
  }

  void applyFontActive(const std::string& id) {
    if (!fonts) return;
    if (!fonts->setActive(id)) {
      showToast("当前字体保存失败");
      return;
    }
    refreshVocabFont();
    showToast(id.empty() ? "已切换为系统默认字体" : "已设为当前字体");
  }

  void ensureImagesLoaded() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty()) return;
    if (!imageStore || imageStore->projectDirectory != dir) {
      imageStore = std::make_unique<ImageStore>(dir);
    }
  }

  void ensureCourseImagesLoaded() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty() || courseId.empty()) return;
    if (!courseImageStore || courseImageStore->projectDirectory != dir ||
        courseImageStore->courseId != courseId) {
      courseImageStore = std::make_unique<ImageStore>(dir, courseId);
    }
  }

  ImageStore* activeImageStore() {
    if (courseImageScope) {
      ensureCourseImagesLoaded();
      return courseImageStore.get();
    }
    ensureImagesLoaded();
    return imageStore.get();
  }

  void openImages() {
    courseImageScope = false;
    ensureImagesLoaded();
    screen = Screen::Images;
  }

  void openCourseImages() {
    courseImageScope = true;
    courseImageId = courseId;
    ensureCourseImagesLoaded();
    screen = Screen::Images;
  }

  std::string optionImageFor(int index) const {
    if (index < 0 || index >= static_cast<int>(editQuestion.optionItems.size())) return {};
    for (const auto& item : editQuestion.optionItems[index]) {
      if (!item.image.empty()) return item.image;
    }
    return {};
  }

  bool hasAnyOptionImage() const {
    for (const auto& group : editQuestion.optionItems) {
      for (const auto& item : group) {
        if (!item.image.empty()) return true;
      }
    }
    return false;
  }

  bool optionFilled(int index, const char* text) const {
    const std::string value = text == nullptr ? std::string() : trimCopy(text);
    return !value.empty() || !optionImageFor(index).empty();
  }

  void setOptionImage(int index, const std::string& path) {
    if (index < 0 || index >= 4) return;
    while (static_cast<int>(editQuestion.optionItems.size()) <= index) {
      editQuestion.optionItems.push_back({});
    }
    auto& group = editQuestion.optionItems[index];
    if (group.empty()) {
      QuestionOptionItem item;
      item.kind = "text";
      group.push_back(item);
    }
    for (auto& item : group) item.image.clear();
    group.front().image = path;
    questionDirty = true;
  }

  void clearOptionImage(int index) {
    if (index < 0 || index >= static_cast<int>(editQuestion.optionItems.size())) return;
    for (auto& item : editQuestion.optionItems[index]) item.image.clear();
    questionDirty = true;
  }

  void openOptionImagePicker(int index) {
    if (index < 0 || index >= 4) return;
    ensureCourseImagesLoaded();
    optionImagePickerIndex = index;
    optionImagePickerForQuestion = false;
    optionImagePickerOpen = true;
  }

  void ensureQuestionImageScoped() {
    ensureCourseImagesLoaded();
    if (!courseImageStore || editQuestion.image.empty()) return;
    if (isCourseImagePath(currentProjectDirectory(), courseId, editQuestion.image)) {
      const fs::path existing = imageAbsolute(editQuestion.image);
      if (fs::is_regular_file(existing)) courseImageStore->registerFile(existing);
      return;
    }
    const fs::path source = imageAbsolute(editQuestion.image);
    if (!fs::is_regular_file(source)) return;
    fs::path copied;
    std::string error;
    if (!copyImageToCourse(currentProjectDirectory(), courseId, source, editQuestion.id,
                           copied, error)) {
      showToast("无法复制到课程图片目录：" + error);
      return;
    }
    const fs::path relative = copied.lexically_relative(currentProjectDirectory());
    if (relative.empty()) return;
    editQuestion.image = relative.generic_string();
    courseImageStore->registerFile(copied);
  }

  void ensureOptionImagesScoped() {
    ensureCourseImagesLoaded();
    if (!courseImageStore) return;
    for (auto& group : editQuestion.optionItems) {
      for (auto& item : group) {
        if (item.image.empty()) continue;
        if (isCourseImagePath(currentProjectDirectory(), courseId, item.image)) {
          const fs::path existing = imageAbsolute(item.image);
          if (fs::is_regular_file(existing)) courseImageStore->registerFile(existing);
          continue;
        }
        const fs::path source = imageAbsolute(item.image);
        if (!fs::is_regular_file(source)) continue;
        fs::path copied;
        std::string error;
        if (!copyImageToCourse(currentProjectDirectory(), courseId, source, editQuestion.id,
                               copied, error)) {
          showToast("无法复制到课程图片目录：" + error);
          continue;
        }
        const fs::path relative = copied.lexically_relative(currentProjectDirectory());
        if (relative.empty()) continue;
        item.image = relative.generic_string();
        courseImageStore->registerFile(copied);
      }
    }
  }

  fs::path imageAbsolute(const std::string& relative) const {
    if (relative.empty()) return {};
    return (currentProjectDirectory() / pathFromUtf8(relative)).lexically_normal();
  }

  void deletePendingImage() {
    if (!pendingImagePath.empty()) {
      std::error_code ec;
      fs::remove(pathFromUtf8(pendingImagePath), ec);
      pendingImagePath.clear();
    }
  }

  void openImageCode(const std::string& id, const std::string& file = "") {
    imageCodeOpen = true;
    imageCodeCourse = courseImageScope;
    imageCodeId = id;
    imageCodeFile = file;
    imageCodeInput[0] = '\0';
    ImageStore* store = activeImageStore();
    if (store && !id.empty()) {
      const ImageEntry* image = store->find(id);
      if (image) {
        imageCodeFile = image->file;
        std::snprintf(imageCodeInput, sizeof(imageCodeInput), "%s", image->code.c_str());
      }
    }
  }

  void loadCropSource(const fs::path& source) {
    if (cropTexture) { SDL_DestroyTexture(cropTexture); cropTexture = nullptr; }
    if (cropSurface) { SDL_FreeSurface(cropSurface); cropSurface = nullptr; }
    cropSurface = IMG_Load(utf8(source).c_str());
    if (!cropSurface) { showToast("图片无法解码"); return; }
    cropTexture = SDL_CreateTextureFromSurface(renderer, cropSurface);
    cropSourcePath = source;
    cropX = 0.1f;
    cropY = 0.1f;
    cropW = 0.8f;
    cropH = 0.8f;
    cropOpen = true;
  }

  void closeCrop() {
    cropOpen = false;
    if (cropTexture) { SDL_DestroyTexture(cropTexture); cropTexture = nullptr; }
    if (cropSurface) { SDL_FreeSurface(cropSurface); cropSurface = nullptr; }
  }

  void applyCrop() {
    if (!cropSurface || !cropOpen) return;
    const int sx = std::clamp(static_cast<int>(cropX * cropSurface->w), 0, cropSurface->w - 1);
    const int sy = std::clamp(static_cast<int>(cropY * cropSurface->h), 0, cropSurface->h - 1);
    const int sw = std::max(1, std::min(std::max(32, static_cast<int>(cropW * cropSurface->w)),
                                        cropSurface->w - sx));
    const int sh = std::max(1, std::min(std::max(32, static_cast<int>(cropH * cropSurface->h)),
                                        cropSurface->h - sy));
    SDL_Surface* cropped = SDL_CreateRGBSurfaceWithFormat(0, sw, sh, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!cropped) { showToast("裁剪失败"); return; }
    SDL_Rect sourceRect{sx, sy, sw, sh};
    SDL_BlitSurface(cropSurface, &sourceRect, cropped, nullptr);
    std::error_code ec;
    fs::path directory = currentProjectDirectory() / "resources" / "images";
    fs::create_directories(directory, ec);
    std::string id = Store::newUuid();
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    fs::path target = directory / ("pending_" + id + ".png");
    if (IMG_SavePNG(cropped, utf8(target).c_str()) != 0) {
      SDL_FreeSurface(cropped);
      showToast("裁剪保存失败");
      return;
    }
    SDL_FreeSurface(cropped);
    deletePendingImage();
    pendingImagePath = utf8(target);
    editEntry.image = "resources/images/" + utf8(target.filename());
    editEntry.imageWidth = sw;
    editEntry.imageHeight = sh;
    editDirty = true;
    closeCrop();
    showToast("已生成裁剪图片（待保存）");
  }

  void openDrawPreset() {
    drawPresetOpen = true;
    drawPresetWidth = 512;
    drawPresetHeight = 512;
  }

  void startDrawing() {
    if (drawCanvas.surface) { SDL_FreeSurface(drawCanvas.surface); drawCanvas.surface = nullptr; }
    if (drawCanvas.texture) { SDL_DestroyTexture(drawCanvas.texture); drawCanvas.texture = nullptr; }
    drawCanvas.width = std::clamp(drawPresetWidth, 32, 4096);
    drawCanvas.height = std::clamp(drawPresetHeight, 32, 4096);
    drawCanvas.surface = SDL_CreateRGBSurfaceWithFormat(0, drawCanvas.width, drawCanvas.height,
                                                        32, SDL_PIXELFORMAT_ARGB8888);
    if (!drawCanvas.surface) { showToast("画布创建失败"); return; }
    drawCanvas.strokes.clear();
    drawCanvas.redo.clear();
    canvasClear(drawCanvas);
    drawPresetOpen = false;
    drawOpen = true;
  }

  void closeDrawing() {
    drawOpen = false;
    if (drawCanvas.texture) { SDL_DestroyTexture(drawCanvas.texture); drawCanvas.texture = nullptr; }
    if (drawCanvas.surface) { SDL_FreeSurface(drawCanvas.surface); drawCanvas.surface = nullptr; }
    drawCanvas.strokes.clear();
    drawCanvas.redo.clear();
  }

  void saveDrawing() {
    if (!drawCanvas.surface) return;
    std::error_code ec;
    fs::path directory = currentProjectDirectory() / "resources" / "images";
    fs::create_directories(directory, ec);
    std::string id = Store::newUuid();
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    fs::path target = directory / ("pending_" + id + ".png");
    if (!canvasSavePng(drawCanvas, target)) { showToast("手绘保存失败"); return; }
    deletePendingImage();
    pendingImagePath = utf8(target);
    editEntry.image = "resources/images/" + utf8(target.filename());
    editEntry.imageWidth = drawCanvas.width;
    editEntry.imageHeight = drawCanvas.height;
    editDirty = true;
    closeDrawing();
    showToast("已生成手绘图片（待保存）");
  }

  void removeEditorAudio() {
    if (!pendingAudioPath.empty()) deletePendingAudio();
    else if (!editEntry.audio.empty()) removedAudioPath = editEntry.audio;
    editEntry.audio.clear();
    editEntry.audioStart = 0.0;
    editEntry.audioEnd = 0.0;
    editEntry.audioDuration = 0;
    editDirty = true;
    ttsGeneratedAudio = false;
  }

  void removeEditorImage() {
    if (!pendingImagePath.empty()) deletePendingImage();
    else if (!editEntry.image.empty()) removedImagePath = editEntry.image;
    editEntry.image.clear();
    editEntry.imageWidth = 0;
    editEntry.imageHeight = 0;
    editDirty = true;
  }

  void ensureAudioLoaded() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty()) return;
    if (!audioStore || audioStore->projectDirectory != dir) {
      audioStore = std::make_unique<AudioStore>(dir);
    }
  }

  void openAudios() {
    courseAudioScope = false;
    ensureAudioLoaded();
    screen = Screen::Audios;
  }

  void ensureCourseAudioLoaded() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty() || courseId.empty()) return;
    if (!courseAudioStore || courseAudioStore->projectDirectory != dir ||
        courseAudioStore->courseId != courseId) {
      courseAudioStore = std::make_unique<AudioStore>(dir, courseId);
    }
  }

  void openCourseAudios() {
    courseAudioScope = true;
    courseAudioId = courseId;
    ensureCourseAudioLoaded();
    screen = Screen::Audios;
  }

  void openProjectResources() {
    resourceScopeCourse = false;
    courseAudioScope = false;
    screen = Screen::Resources;
  }

  void openCourseResources() {
    resourceScopeCourse = true;
    courseAudioScope = false;
    screen = Screen::Resources;
  }

  void openCourseVocabHints() {
    vocabHintPickerOpen = false;
    vocabHintEditorOpen = false;
    vocabHintDeleteOpen = false;
    vocabHintSearch[0] = 0;
    vocabHintEditBody[0] = 0;
    courseVocabHintsLoaded = false;
    screen = Screen::VocabHints;
  }

  void ensureCourseVocabHintsLoaded() {
    if (courseId.empty()) {
      courseVocabHints.clear();
      courseVocabHintsCourseId.clear();
      courseVocabHintsLoaded = false;
      return;
    }
    if (courseVocabHintsLoaded && courseVocabHintsCourseId == courseId) return;
    CourseVocabHints store(currentProjectDirectory(), courseId);
    courseVocabHints = store.hints;
    courseVocabHintsCourseId = courseId;
    courseVocabHintsLoaded = true;
  }

  bool saveCourseVocabHints() {
    if (courseId.empty()) return false;
    CourseVocabHints store(currentProjectDirectory(), courseId);
    store.hints = courseVocabHints;
    const bool ok = store.save();
    courseVocabHintsLoaded = true;
    courseVocabHintsCourseId = courseId;
    return ok;
  }

  fs::path audioAbsolute(const std::string& relative) const {
    if (relative.empty()) return {};
    return (currentProjectDirectory() / pathFromUtf8(relative)).lexically_normal();
  }

  std::string projectTtsLang() const {
    return project.ttsLang.empty() ? "en-US" : project.ttsLang;
  }

  fs::path ttsCachePath(const std::string& text, const std::string& lang) const {
    const std::string key = normalizeTtsLang(lang) + "\n" + text;
    std::size_t hash = std::hash<std::string>{}(key);
    std::error_code ec;
    fs::path directory = fs::temp_directory_path(ec) / "nostongue-forge-tts";
    if (ec) directory = fs::path("/tmp") / "nostongue-forge-tts";
    fs::create_directories(directory, ec);
    char name[64];
    std::snprintf(name, sizeof(name), "tts_%016llx.wav",
                  static_cast<unsigned long long>(hash));
    return directory / name;
  }

  struct ListenPlayResult {
    bool playing = false;
    bool synthesized = false;
    bool usedTts = false;
    std::string text;
    std::string lang;
    std::string file;
    std::string error;
  };

  // Synthesizes one short phrase to the local TTS cache and plays it through the
  // existing SDL_mixer path. Used by learning, the listen editor preview and the
  // vocabulary phonetic preview.
  bool playTtsText(const std::string& text, const std::string& lang,
                   std::string* chosenFile = nullptr, std::string* error = nullptr,
                   bool* fromCache = nullptr) {
    const std::string trimmed = trimCopy(text);
    const std::string effectiveLang = normalizeTtsLang(lang);
    if (trimmed.empty()) {
      if (error) *error = "没有可朗读的文本";
      showToast("没有可朗读的文本");
      return false;
    }
    fs::path file = ttsCachePath(trimmed, effectiveLang);
    bool cached = fs::exists(file) && fs::file_size(file) > 64;
    if (fromCache) *fromCache = cached;
    if (!cached) {
      TtsSynthesisResult synth = synthesizeTts(trimmed, effectiveLang, 0.85, file);
      if (!synth.ok) {
        if (error) *error = synth.error;
        showToast("TTS 朗读失败：" + synth.error);
        return false;
      }
    }
    int duration = wavDurationMs(file);
    if (duration <= 0) {
      int detected = 0;
      loadAudioDuration(file, detected);
      duration = detected;
    }
    if (chosenFile) *chosenFile = utf8(file);
    playAudioPath(file, "tts://" + file.filename().string(), 0, duration > 0 ? duration : 60000);
    if (!audioPlaying) {
      if (error) *error = "TTS 音频已生成，但播放失败（无可用音频设备）";
      showToast("TTS 音频已生成，但播放失败（无可用音频设备）");
      return false;
    }
    return true;
  }

  void drawLearningQuestionAudio(const Question& question) {
    if (question.audio.empty()) return;
    const fs::path path = audioAbsolute(question.audio);
    const bool exists = fs::exists(path);
    if (!exists) {
      ImGui::TextColored(ImVec4(0.8f, 0.25f, 0.2f, 1), "题目音频文件缺失：%s",
                         question.audio.c_str());
      return;
    }
    if (questionAudioAutoId != question.id) {
      questionAudioAutoId = question.id;
      std::fprintf(stderr, "FORGE_LEARN questionAudio %s %lld..%lld\n",
                   question.audio.c_str(), static_cast<long long>(question.audioStart),
                   static_cast<long long>(question.audioEnd));
      playAudioFile(question.audio, static_cast<int>(question.audioStart),
                    static_cast<int>(question.audioEnd));
    }
    const bool playing = audioPlaying && playingAudioFile == question.audio;
    ImGui::PushID(("##question_audio" + question.id).c_str());
    if (ImGui::Button((playing ? "播放中…##question_audio_btn"
                              : "播放题目音频##question_audio_btn"), ImVec2(160, 30))) {
      std::fprintf(stderr, "FORGE_LEARN questionAudio %s %lld..%lld\n",
                   question.audio.c_str(), static_cast<long long>(question.audioStart),
                   static_cast<long long>(question.audioEnd));
      playAudioFile(question.audio, static_cast<int>(question.audioStart),
                    static_cast<int>(question.audioEnd));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("题目音频（非 listen 通用，音频优先）");
    ImGui::PopID();
  }

  ListenPlayResult playListenAudio(const Question& question) {
    ListenPlayResult result;
    const fs::path audioPath = audioAbsolute(question.audio);
    const bool audioExists = !question.audio.empty() && fs::exists(audioPath);
    if (audioExists) {
      result.usedTts = false;
      result.text = question.tts;
      result.lang = resolveTtsLang(question.ttsLang, projectTtsLang());
      result.file = question.audio;
      std::fprintf(stderr, "FORGE_LEARN listenPlay %s %lld..%lld\n",
                   question.audio.c_str(),
                   static_cast<long long>(question.audioStart),
                   static_cast<long long>(question.audioEnd));
      playAudioFile(question.audio, static_cast<int>(question.audioStart),
                    static_cast<int>(question.audioEnd));
      result.playing = audioPlaying;
      if (!result.playing) result.error = "音频播放失败（无可用音频设备）";
      return result;
    }
    std::string text = trimCopy(question.tts);
    if (text.empty()) text = trimCopy(question.prompt);
    const std::string lang = resolveTtsLang(question.ttsLang, projectTtsLang());
    result.usedTts = true;
    result.text = text;
    result.lang = lang;
    if (text.empty()) {
      result.error = "本题缺少音频，且没有可用的 TTS 朗读文本";
      std::fprintf(stderr, "FORGE_LEARN listenTts unavailable question=%s reason=no-text\n",
                   question.id.c_str());
      showToast(result.error);
      return result;
    }
    std::string file;
    std::string error;
    result.playing = playTtsText(text, lang, &file, &error);
    result.file = file;
    result.error = error;
    result.synthesized = !file.empty() && fs::exists(pathFromUtf8(file));
    std::fprintf(stderr,
                 "FORGE_LEARN listenTts question=%s text=%s lang=%s file=%s playing=%d error=%s\n",
                 question.id.c_str(), text.c_str(), lang.c_str(), file.c_str(),
                 result.playing ? 1 : 0, error.c_str());
    return result;
  }

  std::string ttsPhoneticText(const VocabEntry& entry) const {
    for (const auto& phonetic : entry.phonetics) {
      const std::string value = trimCopy(phonetic);
      if (!value.empty()) return value;
    }
    const std::string phonetic = trimCopy(entry.phonetic);
    if (!phonetic.empty()) return phonetic;
    const std::string text = trimCopy(entry.text);
    if (!text.empty()) return text;
    if (vocabulary) return displayName(entry, vocabulary->entries);
    return {};
  }

  bool generateTtsExampleAudio() {
    const std::string text = ttsPhoneticText(editEntry);
    if (text.empty()) {
      showToast("请先填写音标或文本");
      return false;
    }
    const std::string lang = projectTtsLang();
    std::error_code ec;
    fs::path directory = currentProjectDirectory() / "resources" / "audio";
    fs::create_directories(directory, ec);
    std::string id = Store::newUuid();
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    fs::path target = directory / ("pending_tts_" + id + ".wav");
    TtsSynthesisResult synth = synthesizeTts(text, lang, 0.85, target);
    if (!synth.ok) {
      showToast("生成示例音频失败：" + synth.error);
      return false;
    }
    std::string relative = "resources/audio/" + utf8(target.filename());
    if (!pendingAudioPath.empty()) deletePendingAudio();
    pendingAudioPath = utf8(target);
    editEntry.audio = relative;
    editEntry.audioDuration = synth.durationMs;
    editEntry.audioStart = 0.0;
    editEntry.audioEnd = static_cast<double>(synth.durationMs);
    editDirty = true;
    ttsGeneratedAudio = true;
    showToast("已生成 TTS 示例音频（待保存）");
    return true;
  }

  void deletePendingAudio() {
    if (!pendingAudioPath.empty()) {
      std::error_code ec;
      fs::remove(pathFromUtf8(pendingAudioPath), ec);
      pendingAudioPath.clear();
    }
  }

  void openAudioCode(const std::string& id, const std::string& file = "") {
    audioCodeOpen = true;
    audioCodeId = id;
    audioCodeFile = file;
    audioCodeInput[0] = '\0';
    if (courseAudioScope) ensureCourseAudioLoaded();
    AudioStore* store = courseAudioScope ? courseAudioStore.get() : audioStore.get();
    if (store && !id.empty()) {
      const AudioEntry* audio = store->find(id);
      if (audio) {
        audioCodeFile = audio->file;
        std::snprintf(audioCodeInput, sizeof(audioCodeInput), "%s", audio->code.c_str());
      }
    }
  }

  void importEditorAudio(const fs::path& source) {
    int duration = 0;
    if (!loadAudioDuration(source, duration)) {
      showToast("音频无法解码");
      return;
    }
    std::error_code ec;
    fs::path directory = currentProjectDirectory() / "resources" / "audio";
    fs::create_directories(directory, ec);
    std::string ext = audioExtensionLower(source);
    std::string id = Store::newUuid();
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    fs::path target = directory / ("pending_" + id + ext);
    fs::copy_file(source, target, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      showToast("复制音频失败");
      return;
    }
    deletePendingAudio();
    pendingAudioPath = utf8(target);
    editEntry.audio = "resources/audio/" + utf8(target.filename());
    editEntry.audioDuration = duration;
    editEntry.audioStart = 0.0;
    editEntry.audioEnd = static_cast<double>(duration);
    editDirty = true;
    ttsGeneratedAudio = false;
    showToast("已导入音频（待保存）");
  }

  void stopAudioPlayback() {
    std::fprintf(stderr, "FORGE_LEARN stopAudio\n");
    if (Mix_PlayingMusic()) Mix_HaltMusic();
    if (currentMusic) {
      Mix_FreeMusic(currentMusic);
      currentMusic = nullptr;
    }
    audioPlaying = false;
    playingAudioFile.clear();
    audioPlayDeadline = 0.0;
    audioPlayStart = 0.0;
    audioPlayDuration = 0.0;
  }

  void playAudioPath(const fs::path& path, const std::string& label, int startMs, int endMs) {
    stopAudioPlayback();
    if (path.empty() || !fs::exists(path)) {
      showToast("音频文件不存在");
      return;
    }
    Mix_Music* music = Mix_LoadMUS(utf8(path).c_str());
    if (!music) {
      showToast("音频播放失败（无可用音频设备或格式不支持）");
      return;
    }
    if (Mix_PlayMusic(music, 0) != 0) {
      Mix_FreeMusic(music);
      showToast("音频播放失败（无可用音频设备）");
      return;
    }
    if (startMs > 0) Mix_SetMusicPosition(startMs / 1000.0);
    currentMusic = music;
    audioPlaying = true;
    playingAudioFile = label;
    audioPlayDeadline = ImGui::GetTime() + std::max(0.1, (endMs - startMs) / 1000.0);
    audioPlayStart = ImGui::GetTime();
    audioPlayDuration = std::max(0.1, (endMs - startMs) / 1000.0);
    std::fprintf(stderr, "FORGE_AUDIO play %s label=%s %d..%d\n", utf8(path).c_str(),
                 label.c_str(), startMs, endMs);
  }

  void playAudioFile(const std::string& relative, int startMs, int endMs) {
    playAudioPath(audioAbsolute(relative), relative, startMs, endMs);
  }

  void startRecording() {
    if (recording) return;
    SDL_AudioSpec want{};
    SDL_AudioSpec have{};
    want.freq = 44100;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = recordCallback;
    want.userdata = nullptr;
    recordDevice = SDL_OpenAudioDevice(nullptr, 1, &want, &have, 0);
    if (recordDevice == 0) {
      showToast("无可用录音设备，未开始录制");
      return;
    }
    recordBuffer.clear();
    gRecordBuffer = &recordBuffer;
    recordStart = ImGui::GetTime();
    recording = true;
    SDL_PauseAudioDevice(recordDevice, 0);
    showToast("开始录制…");
  }

  void stopRecording() {
    if (!recording) return;
    SDL_PauseAudioDevice(recordDevice, 1);
    SDL_CloseAudioDevice(recordDevice);
    recordDevice = 0;
    gRecordBuffer = nullptr;
    recording = false;
    if (recordBuffer.empty()) {
      showToast("录音为空，未保存");
      return;
    }
    std::error_code ec;
    fs::path directory = currentProjectDirectory() / "resources" / "audio";
    fs::create_directories(directory, ec);
    std::string id = Store::newUuid();
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    fs::path target = directory / ("pending_" + id + ".wav");
    if (!writeWavFile(target, recordBuffer, 44100, 1)) {
      showToast("录音写入失败");
      return;
    }
    if (screen == Screen::QuestionEditor) {
      fs::path courseDirectory = currentProjectDirectory() /
          pathFromUtf8(courseAudioDir(currentProjectDirectory(), courseId));
      fs::create_directories(courseDirectory, ec);
      if (ec) {
        showToast("无法创建课程音频目录");
        return;
      }
      std::string qid = Store::newUuid();
      qid.erase(std::remove(qid.begin(), qid.end(), '-'), qid.end());
      fs::path questionTarget = courseDirectory /
          ("question_" + editQuestion.id + "_" + qid + ".wav");
      fs::rename(target, questionTarget, ec);
      if (ec) {
        showToast("录音保存失败");
        return;
      }
      fs::path relative = questionTarget.lexically_relative(currentProjectDirectory());
      editQuestion.audio = relative.generic_string();
      editQuestion.audioDuration = static_cast<int>(recordBuffer.size() / 2 * 1000 / 44100);
      editQuestion.audioStart = 0;
      editQuestion.audioEnd = editQuestion.audioDuration;
      AudioStore courseStore(currentProjectDirectory(), courseId);
      courseStore.registerFile(questionTarget);
      questionDirty = true;
      showToast("整句录音完成");
      return;
    }
    deletePendingAudio();
    pendingAudioPath = utf8(target);
    editEntry.audio = "resources/audio/" + utf8(target.filename());
    editEntry.audioDuration = static_cast<int>(recordBuffer.size() / 2 * 1000 / 44100);
    editEntry.audioStart = 0.0;
    editEntry.audioEnd = static_cast<double>(editEntry.audioDuration);
    editDirty = true;
    ttsGeneratedAudio = false;
    showToast("录音完成（待保存）");
  }

  void ensurePosLoaded() {
    fs::path dir = currentProjectDirectory();
    if (dir.empty()) return;
    if (!posStore || posStore->projectDirectory != dir) {
      posStore = std::make_unique<PosStore>(dir);
    }
  }

  void openPos() {
    ensurePosLoaded();
    screen = Screen::Pos;
  }

  void openPosEditor(const std::string& id) {
    ensurePosLoaded();
    posEditId = id;
    posNameInput[0] = '\0';
    posDescriptionInput[0] = '\0';
    posCodeInput[0] = '\0';
    if (posStore && !id.empty()) {
      const PosEntry* entry = posStore->find(id);
      if (entry) {
        std::snprintf(posNameInput, sizeof(posNameInput), "%s", entry->name.c_str());
        std::snprintf(posDescriptionInput, sizeof(posDescriptionInput), "%s",
                      entry->description.c_str());
        std::snprintf(posCodeInput, sizeof(posCodeInput), "%s", entry->code.c_str());
      }
    }
    posEditorOpen = true;
  }

  void savePosEditor() {
    ensurePosLoaded();
    if (!posStore) return;
    std::string name = posNameInput;
    auto trim = [](std::string value) {
      auto notSpace = [](unsigned char c) { return !std::isspace(c); };
      value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
      value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
      return value;
    };
    name = trim(name);
    if (name.empty()) {
      showToast("词性名称不能为空");
      return;
    }
    bool ok = posEditId.empty()
                  ? posStore->create(name, posDescriptionInput, posCodeInput) != nullptr
                  : posStore->update(posEditId, name, posDescriptionInput, posCodeInput);
    if (!ok) {
      showToast("保存词性失败");
      return;
    }
    posStore->load();
    posEditorOpen = false;
    showToast("词性已保存");
  }

  void openBrowser(BrowserMode mode) {
    browserOpen = true;
    browserMode = mode;
    browserError.clear();
    browserDir = store->dataRoot.parent_path();
    if (!fs::exists(browserDir)) browserDir = fs::current_path();
    refreshBrowser();
    if (mode == BrowserMode::ExportConlang) {
      std::string name = Store::sanitizeName(project.name) + ".conlang";
      std::snprintf(browserFileInput, sizeof(browserFileInput), "%s", name.c_str());
    } else {
      browserFileInput[0] = '\0';
    }
    std::snprintf(browserPathInput, sizeof(browserPathInput), "%s",
                  utf8(browserDir).c_str());
  }

  void refreshBrowser() {
    browserEntries.clear();
    std::error_code ec;
    if (!fs::is_directory(browserDir, ec)) return;
    for (const auto& entry : fs::directory_iterator(browserDir, ec)) {
      if (ec) break;
      if (entry.is_directory()) {
        browserEntries.push_back({utf8(entry.path().filename()), true});
      } else if (entry.is_regular_file()) {
        std::string ext = utf8(entry.path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool accepted =
            browserMode == BrowserMode::ImportFont
                ? (ext == ".ttf" || ext == ".otf" || ext == ".ttc")
                : browserMode == BrowserMode::ImportImage
                      ? supportedImageExtension(ext)
                      : browserMode == BrowserMode::ImportAudio
                            ? supportedAudioExtension(ext)
                            : browserMode == BrowserMode::ImportLexicon
                                  ? (ext == ".jsonl" || ext == ".json" || ext == ".txt")
                                  : endsWithConlang(entry.path());
        if (accepted) browserEntries.push_back({utf8(entry.path().filename()), false});
      }
    }
    std::sort(browserEntries.begin(), browserEntries.end(),
              [](const BrowserEntry& a, const BrowserEntry& b) {
                if (a.directory != b.directory) return a.directory > b.directory;
                return a.name < b.name;
              });
  }

  void navigateBrowser(const fs::path& target) {
    std::error_code ec;
    if (!fs::is_directory(target, ec)) {
      browserError = "目录不存在";
      return;
    }
    browserDir = target;
    std::snprintf(browserPathInput, sizeof(browserPathInput), "%s",
                  utf8(browserDir).c_str());
    refreshBrowser();
    browserError.clear();
  }

  void runLexiconImport(const fs::path& file, LexiconImportMode mode,
                         const std::map<std::string, LexiconDuplicateChoice>* choices) {
    ensureVocabularyLoaded();
    ensurePosLoaded();
    LexiconImportSummary summary;
    std::string error;
    if (!importLexiconJsonl(file, store->projectDirectory(folder), mode, choices,
                            summary, error)) {
      showToast("导入失败：" + error);
      return;
    }
    if (summary.needsDuplicateChoice) {
      pendingLexiconFile = file;
      pendingLexiconMode = mode;
      pendingDuplicateGroupList = summary.duplicateGroupList;
      pendingDuplicateChoices.clear();
      for (const auto& group : summary.duplicateGroupList) {
        pendingDuplicateChoices[group.key] = LexiconDuplicateChoice::KeepFirst;
      }
      lexiconDuplicatePrompt = true;
      return;
    }
    if (vocabulary) vocabulary->load();
    if (posStore) posStore->load();
    screen = Screen::Vocabulary;
    showToast("导入完成：新增 " + std::to_string(summary.added) + "，更新 "
              + std::to_string(summary.updated) + "，合并 "
              + std::to_string(summary.merged) + "，重复 "
              + std::to_string(summary.duplicates) + "，无效 "
              + std::to_string(summary.invalid) + "，新词性 "
              + std::to_string(summary.newPos));
  }

  void applyBrowser() {
    std::string filename = browserFileInput;
    if (filename.empty()) {
      browserError = "请选择或输入文件名";
      return;
    }
    fs::path target = browserDir / pathFromUtf8(filename);
    if (browserMode == BrowserMode::ExportConlang) {
      if (!endsWithConlang(target)) target += ".conlang";
      std::string error;
      if (!store->exportProject(folder, target, error)) {
        browserError = error;
        return;
      }
      browserOpen = false;
      showToast("已导出：" + utf8(target));
      return;
    }
    std::string error;
    if (browserMode == BrowserMode::ImportLexicon) {
      browserOpen = false;
      runLexiconImport(target, lexiconMode, nullptr);
      return;
    }
    if (browserMode == BrowserMode::ImportAudio) {
      browserOpen = false;
      if (audioBrowserForEditor) {
        audioBrowserForEditor = false;
        importEditorAudio(target);
      } else {
        if (courseAudioScope) ensureCourseAudioLoaded();
        else ensureAudioLoaded();
        AudioStore* store = courseAudioScope ? courseAudioStore.get() : audioStore.get();
        if (!store) { browserError = "音频数据不可用"; return; }
        AudioEntry imported;
        if (!store->importAudio(target, utf8(target.filename()), imported, error)) {
          browserError = error;
          return;
        }
        showToast("已导入音频：" + imported.name);
      }
      return;
    }
    if (browserMode == BrowserMode::ImportImage) {
      browserOpen = false;
      if (imageBrowserForEditor) {
        imageBrowserForEditor = false;
        loadCropSource(target);
        return;
      }
      if (optionImageImportPending) {
        optionImageImportPending = false;
        ensureCourseImagesLoaded();
        if (!courseImageStore) { browserError = "课程图片数据不可用"; return; }
        ImageEntry imported;
        if (!courseImageStore->importImage(target, utf8(target.filename()), imported, error)) {
          browserError = error;
          return;
        }
        applyPickedImage(imported.file);
        showToast("已导入并附到题目/选项：" + imported.name);
        return;
      }
      ImageStore* store = activeImageStore();
      if (!store) { browserError = "图片数据不可用"; return; }
      ImageEntry imported;
      if (!store->importImage(target, utf8(target.filename()), imported, error)) {
        browserError = error;
        return;
      }
      showToast("已导入图片：" + imported.name);
      return;
    }
    if (browserMode == BrowserMode::ImportFont) {
      if (!fonts) loadVocabularyData();
      if (!fonts) {
        browserError = "项目字体数据不可用";
        return;
      }
      FontEntry importedFont;
      if (!fonts->importFont(target, utf8(target.filename()), importedFont, error)) {
        browserError = error;
        return;
      }
      browserOpen = false;
      showToast("已导入字体：" + importedFont.name);
      return;
    }
    ProjectSummary imported;
    if (!store->importConlang(target, imported, error)) {
      browserError = error;
      return;
    }
    refreshProjects();
    browserOpen = false;
    VocabularyStore importedVocabulary(store->projectDirectory(imported.folder));
    int invalidCodes = 0;
    for (const auto& entry : importedVocabulary.entries) {
      for (const auto& code : entry.codes) {
        if (!validTokenCode(code)) ++invalidCodes;
      }
    }
    showToast(invalidCodes > 0
                  ? "已导入项目：" + imported.name + "；有 " + std::to_string(invalidCodes) +
                        " 个词汇编码含 #、< 或 >，请到词汇表修正"
                  : "已导入项目：" + imported.name);
  }
};

void pushVocabFont(App& app) {
  if (app.vocabFont) ImGui::PushFont(app.vocabFont, 0.0f);
  else ImGui::PushFont(nullptr, 22.0f);
}

void popVocabFont() { ImGui::PopFont(); }

bool inputString(const char* label, std::string& value, std::size_t maxLength = 512) {
  char buffer[1024];
  std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
  if (ImGui::InputText(label, buffer, std::min(sizeof(buffer), maxLength))) {
    value = buffer;
    return true;
  }
  return false;
}

void applyStyle(App& app) {
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowRounding = 0.0f;
  style.ChildRounding = 11.0f;
  style.FrameRounding = 8.0f;
  style.PopupRounding = 11.0f;
  style.ScrollbarRounding = 8.0f;
  style.GrabRounding = 8.0f;
  style.WindowBorderSize = 0.0f;
  style.ChildBorderSize = 1.0f;
  style.FrameBorderSize = 0.0f;
  style.WindowPadding = ImVec2(0, 0);
  style.FramePadding = ImVec2(10, 7);
  style.ItemSpacing = ImVec2(9, 8);
  style.ItemInnerSpacing = ImVec2(6, 5);
  style.ScrollbarSize = 10.0f;
  style.FontSizeBase = 18.0f;
  style.AntiAliasedLines = true;

  ImVec4 bg = app.dark ? color(16, 23, 34) : color(238, 241, 246);
  ImVec4 panel = app.dark ? color(24, 33, 48) : color(255, 255, 255);
  ImVec4 panel2 = app.dark ? color(29, 40, 56) : color(246, 248, 251);
  ImVec4 panel3 = app.dark ? color(38, 50, 70) : color(233, 237, 244);
  ImVec4 text = app.dark ? color(232, 237, 247) : color(23, 32, 51);
  ImVec4 muted = app.dark ? color(160, 170, 189) : color(107, 116, 132);
  ImVec4 line = app.dark ? color(43, 56, 76) : color(223, 228, 236);
  ImVec4 accent = app.dark ? color(111, 155, 255) : color(47, 111, 237);
  ImVec4 accentSoft = app.dark ? color(31, 49, 88) : color(232, 239, 255);
  ImVec4 bad = app.dark ? color(240, 125, 125) : color(189, 58, 58);

  auto set = [&](ImGuiCol idx, ImVec4 value) { style.Colors[idx] = value; };
  set(ImGuiCol_Text, text);
  set(ImGuiCol_TextDisabled, muted);
  set(ImGuiCol_WindowBg, bg);
  set(ImGuiCol_ChildBg, panel);
  set(ImGuiCol_PopupBg, panel);
  set(ImGuiCol_Border, line);
  set(ImGuiCol_FrameBg, panel2);
  set(ImGuiCol_FrameBgHovered, panel3);
  set(ImGuiCol_FrameBgActive, panel3);
  set(ImGuiCol_TitleBg, panel);
  set(ImGuiCol_TitleBgActive, panel);
  set(ImGuiCol_Button, panel2);
  set(ImGuiCol_ButtonHovered, panel3);
  set(ImGuiCol_ButtonActive, accentSoft);
  set(ImGuiCol_Header, accentSoft);
  set(ImGuiCol_HeaderHovered, panel3);
  set(ImGuiCol_HeaderActive, accentSoft);
  set(ImGuiCol_CheckMark, accent);
  set(ImGuiCol_SliderGrab, accent);
  set(ImGuiCol_SliderGrabActive, accent);
  set(ImGuiCol_ScrollbarBg, bg);
  set(ImGuiCol_ScrollbarGrab, panel3);
  set(ImGuiCol_Separator, line);
  set(ImGuiCol_ResizeGrip, panel3);
  set(ImGuiCol_Tab, panel2);
  set(ImGuiCol_TabHovered, accentSoft);
  set(ImGuiCol_TabSelected, accentSoft);
  set(ImGuiCol_ModalWindowDimBg, ImVec4(0.03f, 0.05f, 0.09f, 0.48f));
  style.Colors[ImGuiCol_Text] = text;
  style.Colors[ImGuiCol_Button] = panel2;
  style.Colors[ImGuiCol_ButtonHovered] = panel3;
  style.Colors[ImGuiCol_ButtonActive] = accentSoft;
  style.Colors[ImGuiCol_NavCursor] = accent;
  (void)bad;
}

ImFont* loadFont(App& app) {
  ImGuiIO& io = ImGui::GetIO();
  std::vector<std::string> candidates;
  if (const char* env = std::getenv("FORGE_FONT")) {
    if (*env) candidates.push_back(env);
  }
  candidates.push_back("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc");
  candidates.push_back("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc");
  candidates.push_back("C:/Windows/Fonts/msyh.ttc");
  candidates.push_back("C:/Windows/Fonts/msyhbd.ttc");
  candidates.push_back("C:/Windows/Fonts/simhei.ttf");
  candidates.push_back("C:/Windows/Fonts/segoeui.ttf");
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (!fs::exists(pathFromUtf8(candidate), ec)) continue;
    ImFontConfig config;
    config.FontNo = 0;
    config.OversampleH = 2;
    config.OversampleV = 2;
    config.PixelSnapH = true;
    ImFont* font = addFontFromPath(
        pathFromUtf8(candidate), 18.0f, &config,
        io.Fonts->GetGlyphRangesChineseFull());
    if (font) {
      app.font = font;
      addLatinFallback(18.0f);
      const char* boldPaths[] = {
          "/usr/share/fonts/noto-cjk/NotoSansCJK-Bold.ttc",
          "/usr/share/fonts/noto-cjk/NotoSansCJK-Black.ttc",
          "C:/Windows/Fonts/msyhbd.ttc",
      };
      for (const char* boldPath : boldPaths) {
        std::error_code ec;
        if (!fs::exists(pathFromUtf8(boldPath), ec)) continue;
        ImFontConfig boldCfg;
        boldCfg.FontNo = 0;
        boldCfg.OversampleH = 2;
        boldCfg.OversampleV = 2;
        app.richBoldFont = addFontFromPath(pathFromUtf8(boldPath), 18.0f, &boldCfg,
                                           io.Fonts->GetGlyphRangesChineseFull());
        if (app.richBoldFont) break;
      }
      const char* italicPaths[] = {
          "/usr/share/fonts/Adwaita/AdwaitaSans-Italic.ttf",
          "/usr/share/fonts/gsfonts/NimbusSans-Italic.otf",
      };
      for (const char* italicPath : italicPaths) {
        std::error_code ec;
        if (!fs::exists(pathFromUtf8(italicPath), ec)) continue;
        ImFontConfig italicCfg;
        italicCfg.OversampleH = 2;
        italicCfg.OversampleV = 2;
        app.richItalicFont = addFontFromPath(pathFromUtf8(italicPath), 18.0f, &italicCfg,
                                             io.Fonts->GetGlyphRangesDefault());
        if (app.richItalicFont) {
          ImFontConfig merge;
          merge.MergeMode = true;
          merge.OversampleH = 2;
          merge.OversampleV = 2;
          addFontFromPath(pathFromUtf8("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"),
                          18.0f, &merge, io.Fonts->GetGlyphRangesChineseFull());
          break;
        }
      }
      return font;
    }
  }
  app.font = io.Fonts->AddFontDefault();
  return app.font;
}

void textAt(ImVec2 position, ImU32 colorValue, const std::string& text, float size = 0.0f) {
  ImDrawList* draw = ImGui::GetWindowDrawList();
  if (size <= 0.0f) size = ImGui::GetFontSize();
  draw->AddText(ImGui::GetFont(), size, position, colorValue, text.c_str());
}

void pageTitle(const std::string& eyebrow, const std::string& title, const std::string& subtitle) {
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_CheckMark]);
  ImGui::TextUnformatted(eyebrow.c_str());
  ImGui::PopStyleColor();
  ImGui::PushFont(nullptr, 27.0f);
  ImGui::TextUnformatted(title.c_str());
  ImGui::PopFont();
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::TextWrapped("%s", subtitle.c_str());
  ImGui::PopStyleColor();
}

void topBar(App& app) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, app.dark ? ImVec4(0.094f, 0.129f, 0.188f, 1.0f)
                                                   : ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
  ImGui::BeginChild("##topbar", ImVec2(0, 64), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_NoScrollbar);
  ImGui::SetCursorPos(ImVec2(20, 12));
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_CheckMark]);
  ImGui::PushFont(nullptr, 19.0f);
  ImGui::TextUnformatted("NOSTONGUE FORGE");
  ImGui::PopFont();
  ImGui::PopStyleColor();
  ImGui::SameLine();
  ImGui::SetCursorPosY(31);
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::TextUnformatted("DESKTOP · SDL2");
  ImGui::PopStyleColor();

  const float width = ImGui::GetWindowWidth();
  ImGui::SetCursorPos(ImVec2(width - 110, 17));
  if (ImGui::Button(app.dark ? "浅色" : "深色", ImVec2(86, 30))) {
    app.dark = !app.dark;
    app.store->saveTheme(app.dark);
    applyStyle(app);
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
}

void footer(const App& app) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, app.dark ? ImVec4(0.094f, 0.129f, 0.188f, 1.0f)
                                                   : ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
  ImGui::BeginChild("##footer", ImVec2(0, 36), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_NoScrollbar);
  ImGui::SetCursorPos(ImVec2(20, 8));
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::TextUnformatted("数据目录");
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_Text]);
  ImGui::TextUnformatted(utf8(app.store->dataRoot).c_str());
  ImGui::PopStyleColor();
  ImGui::PopStyleColor();
  ImGui::SameLine();
  ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 100);
  ImGui::TextUnformatted("v0.3.0");
  ImGui::EndChild();
  ImGui::PopStyleColor();
}

void cardStatsText(const ProjectSummary& project, std::string& stats) {
  stats = fmt("章 %d   ·   关 %d   ·   题 %d   ·   词 %d",
              project.stats.chapters, project.stats.courses,
              project.stats.questions, project.words);
}

void drawRichText(App& app, const std::string& source, float scale = 1.0f);

void renderHelp(App& app) {
  app.ensureVocabularyLoaded();
  if (!app.helpShowTags) {
    pageTitle("HELP", "帮助", "Nostongue Forge 使用帮助");
    if (ImGui::Button("格式标签用法", ImVec2(220, 40))) app.helpShowTags = true;
    ImGui::Spacing();
    ImGui::TextWrapped("格式标签帮助页本身由新的富文本渲染器绘制；支持词条、资源、颜色、字号、字体、表格、边框、下划线、换行和转义。");
    ImGui::Spacing();
    ImGui::TextDisabled("常用入口");
    ImGui::TextWrapped("项目资源：词汇、字体、图片、音频编码\n题目编辑器：编辑 / 文本效果预览切换\n标签示例：#<word#aaa#>、#<img#图片编码#>、#<audio#音频编码#>、#<font#字体编码#文本#>");
    return;
  }
  if (ImGui::Button("← 帮助", ImVec2(110, 30))) { app.helpShowTags = false; return; }
  ImGui::SameLine();
  ImGui::TextDisabled("格式标签用法");
  ImGui::Spacing();
  ImGui::PushFont(nullptr, 23.0f);
  ImGui::TextUnformatted("格式标签帮助");
  ImGui::PopFont();
  ImGui::TextWrapped("所有题目文本都支持 #<...> 富文本标签。普通 #<编码> 仍是词汇引用；内容含 # 时按功能标签解析；未知或不完整标签原样显示，不会崩溃。");
  ImGui::Spacing();
  ImGui::TextDisabled("效果预览（由同一渲染器绘制）");
  std::string source;
  source += "#<title#1#富文本效果#>#<endl#>";
  source += "普通文本 + #<color#ff3366#彩色#<size#1.25#缩放#>#> + #<strong#Strong 加粗#> + #<b#Bold 粗体#> + #<i#Italic 斜体#> + #<underline#ff9900#彩色下划线#>#<endl#>";
  source += "紧邻子标签：#<underline#ff0000##<color#ffff00#aaa>>#<endl#>8 位颜色：#<underline#FF0000FF#八位蓝#>#<endl#>";
  source += "转义：#<l#> 小于、#<r#> 大于、#<s#> 井号；换行用 #<endl#>。#<endl#>";
  const VocabEntry* text = nullptr;
  const VocabEntry* unicode = nullptr;
  const VocabEntry* combo = nullptr;
  const VocabEntry* imageWord = nullptr;
  if (app.vocabulary) {
    for (const auto& entry : app.vocabulary->entries) {
      if (!text && entry.type == "text" && !entry.codes.empty()) text = &entry;
      if (!unicode && entry.type == "unicode" && !entry.codes.empty()) unicode = &entry;
      if (!combo && entry.type == "combo" && !entry.codes.empty()) combo = &entry;
      if (!imageWord && entry.type == "image" && !entry.codes.empty()) imageWord = &entry;
    }
  }
  if (text) source += "word：" + std::string("#<word#") + text->codes.front() + "#>#<endl#>";
  if (unicode) source += "Unicode：" + std::string("#<word#") + unicode->codes.front() + "#>#<endl#>";
  if (combo) source += "组合：" + std::string("#<word#") + combo->codes.front() + "#>#<endl#>";
  if (imageWord) source += "手写图片词：" + std::string("#<word#") + imageWord->codes.front() + "#>#<endl#>";
  if (text && !text->audio.empty()) source += "wordaudio：" + std::string("#<wordaudio#") + text->codes.front() + "#>#<endl#>";
  app.ensureImagesLoaded();
  app.ensureCourseImagesLoaded();
  const ImageEntry* imageResource = nullptr;
  if (app.imageStore) for (const auto& image : app.imageStore->images) if (!image.code.empty()) imageResource = &image;
  if (!imageResource && app.courseImageStore) for (const auto& image : app.courseImageStore->images) if (!image.code.empty()) imageResource = &image;
  if (imageResource) source += "img：" + std::string("#<img#") + imageResource->code + "#>#<endl#>";
  app.ensureAudioLoaded();
  app.ensureCourseAudioLoaded();
  const AudioEntry* audioResource = nullptr;
  if (app.audioStore) for (const auto& audio : app.audioStore->audios) if (!audio.code.empty()) audioResource = &audio;
  if (!audioResource && app.courseAudioStore) for (const auto& audio : app.courseAudioStore->audios) if (!audio.code.empty()) audioResource = &audio;
  if (audioResource) source += "audio：" + std::string("#<audio#") + audioResource->code + "#>#<endl#>";
  if (app.fonts && !app.fonts->fonts.empty()) {
    const FontEntry* font = &app.fonts->fonts.front();
    if (!font->code.empty()) source += "font：" + std::string("#<font#") + font->code + "#Font ABC / 字体示例#>#<endl#>";
  }
  source += "table：#<table#行1<格A#<b#格B粗#>>#行2<格C#格D>>#<endl#>";
  source += "手写词 wordaudio：#<wordaudio#imgword#>#<endl#>";
  source += "宽表压力测试（可横向滑动）：#<endl#>";
  source += "#<table#表头<#<b#粗体#>#<i#斜体#>#<color#ff3366#彩色#>#<font#pfont#字体#>#<img#pimg#>#<audio#paud#>#<underline#ff9900#下划线#>#<wordaudio#imgword#>>#第1行<#<word#aaa#>#<u12#>#<combo#>#<b#B#>#<i#I#>#<color#00aa00#绿#>#<img#pimg#>#<audio#paud#>>#第2行<#<s#转义#>#<l#小于#>#<r#大于#>#<no-such#未知#>#<img#missing#>#<audio#missing#>#<word#missing#>#<font#bad#字体#>>>#<endl#>";
  source += "block：#<block#ff3366#fff3cd#2#边框/填充框#>#<endl#>";
  source += "未知标签安全显示：#<no-such-tag#x#>";
  drawRichText(app, source);
  ImGui::Spacing();
  ImGui::TextDisabled("语法速查");
  ImGui::TextWrapped("标签形式：#<名称#参数1#参数2#...>\n"
      "转义：#<l#> = <   #<r#> = >   #<s#> = #   #<endl#> = 换行\n"
      "普通词汇：#<编码#>（全部词条类型，图片词显示图片）\n"
      "word：#<word#编码#>；wordaudio：#<wordaudio#编码#>（示例音频）\n"
      "audio：#<audio#资源编码#>；img：#<img#资源编码#>\n"
      "color：#<color#ff3366#文本#>；size：#<size#1.2#文本#>\n"
      "font：#<font#字体编码#文本#>；strong/b/i；title\n"
      "block：#<block#边框色#填充色#厚度#文本#>\n"
      "underline：#<underline#颜色#文本#>\n"
      "table：#<table#行1<格1#格2>#行2<格3#格4>>\n"
      "颜色：6 位 RRGGBB 或 8 位 AARRGGBB，不写 #；写 # 时使用 #<s#> 转义。");
}

void renderHome(App& app) {
  pageTitle("PROJECT LIBRARY", "我的项目",
            "项目级数据保存在本机；创建、结构、题目与导入导出均可离线使用。");
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 360;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("帮助", ImVec2(80, 34))) {
    if (!app.projects.empty()) {
      app.folder = app.projects.front().folder;
      app.ensureVocabularyLoaded();
    }
    app.helpShowTags = false;
    app.screen = App::Screen::Help;
  }
  ImGui::SameLine();
  if (ImGui::Button("导入 .conlang", ImVec2(140, 34))) app.openBrowser(App::BrowserMode::ImportConlang);
  ImGui::SameLine();
  if (ImGui::Button("＋ 新建项目", ImVec2(140, 34))) {
    app.openModalText(App::ModalKind::NewProject, "新建项目", "");
    std::snprintf(app.projectNameInput, sizeof(app.projectNameInput), "%s", "桌面测试");
    std::snprintf(app.projectLineInput, sizeof(app.projectLineInput), "%s", "Nortu 自由语");
  }
  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::Text("%zu 个项目 · 置顶优先", app.projects.size());
  ImGui::PopStyleColor();
  ImGui::Spacing();

  if (app.projects.empty()) {
    ImGui::Dummy(ImVec2(0, 45));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 130);
    ImGui::TextUnformatted("◇  还没有项目");
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 210);
    ImGui::TextUnformatted("新建一个语言课程项目，或导入已有的 .conlang。");
    ImGui::PopStyleColor();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 80);
    if (ImGui::Button("新建第一个项目", ImVec2(160, 36))) {
      app.openModalText(App::ModalKind::NewProject, "新建项目", "");
      std::snprintf(app.projectNameInput, sizeof(app.projectNameInput), "%s", "桌面测试");
      std::snprintf(app.projectLineInput, sizeof(app.projectLineInput), "%s", "Nortu 自由语");
    }
    return;
  }

  if (ImGui::BeginTable("##projects", 2,
                        ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX)) {
    for (const auto& project : app.projects) {
      ImGui::TableNextColumn();
      ImGui::PushID(project.folder.c_str());
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
      ImGui::BeginChild("##card", ImVec2(0, 154), ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_NoScrollbar);
      ImVec2 start = ImGui::GetCursorScreenPos();
      ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
      bool clicked = ImGui::Selectable("##card_select", false,
                                       ImGuiSelectableFlags_AllowOverlap,
                                       ImVec2(ImGui::GetContentRegionAvail().x, 126));
      ImGui::PopStyleColor();
      const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
      const ImU32 muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
      const ImU32 accent = ImGui::GetColorU32(ImGuiCol_CheckMark);
      textAt(start + ImVec2(14, 12), accent, "N", 22.0f);
      textAt(start + ImVec2(44, 12), textColor, project.name, 19.0f);
      textAt(start + ImVec2(44, 39), muted, project.courseLine.empty() ? "未设置课程线" : project.courseLine, 13.0f);
      std::string stats;
      cardStatsText(project, stats);
      textAt(start + ImVec2(14, 72), muted, stats, 13.0f);
      textAt(start + ImVec2(14, 103), muted, formatTime(project.updated > 0 ? project.updated : project.createdAt), 12.0f);
      textAt(start + ImVec2(14, 103), muted, "", 12.0f);
      if (project.pinned) {
        textAt(start + ImVec2(ImGui::GetContentRegionAvail().x - 58, 14), accent, "置顶", 11.0f);
      }
      ImGui::SetCursorScreenPos(start + ImVec2(ImGui::GetContentRegionAvail().x - 35, 8));
      ImGui::SetNextItemAllowOverlap();
      if (ImGui::Button("⋯", ImVec2(30, 27))) ImGui::OpenPopup("##card_menu");
      if (ImGui::BeginPopup("##card_menu")) {
        if (ImGui::MenuItem(project.pinned ? "取消置顶" : "置顶项目")) app.togglePin(project.folder);
        if (ImGui::MenuItem("导出 .conlang")) {
          app.folder = project.folder;
          ProjectSummary p;
          Structure s;
          if (app.store->loadProject(project.folder, p, s)) {
            app.project = p;
            app.openBrowser(App::BrowserMode::ExportConlang);
          }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("删除项目")) {
          app.openModalConfirm(App::ModalKind::ConfirmProject, "删除项目",
                               "确定删除「" + project.name + "」吗？项目目录及其所有文件会被递归删除，此操作不可撤销。",
                               project.folder);
        }
        ImGui::EndPopup();
      }
      if (clicked) app.openCardDialog(project.folder);
      ImGui::EndChild();
      ImGui::PopStyleColor();
      ImGui::PopID();
      ImGui::Spacing();
    }
    ImGui::EndTable();
  }
}

void renderStructure(App& app) {
  if (ImGui::Button("← 项目", ImVec2(90, 30))) {
    app.screen = App::Screen::Home;
    app.refreshProjects();
    return;
  }
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::TextUnformatted("/");
  ImGui::SameLine();
  ImGui::TextUnformatted(app.project.name.c_str());
  ImGui::PopStyleColor();
  ImGui::Spacing();
  const Stats stats = countStructure(app.structure);
  pageTitle("STRUCTURE", app.project.name,
            fmt("%d 章 · %d 单元 · %d 课程 · %d 题", stats.chapters, stats.units,
                stats.courses, stats.questions));
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 300;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("项目资源", ImVec2(120, 34))) app.openProjectResources();
  ImGui::SameLine();
  if (ImGui::Button("＋ 新建章节", ImVec2(140, 34))) {
    app.openModalText(App::ModalKind::AddChapter, "新建章节", "未命名章节");
  }
  ImGui::Spacing();

  if (app.structure.chapters.empty()) {
    ImGui::Dummy(ImVec2(0, 50));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 150);
    ImGui::TextDisabled("还没有章节，点击右上角新建章节开始。");
    return;
  }

  for (auto& chapter : app.structure.chapters) {
    ImGui::PushID(chapter.id.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##chapter", ImVec2(0, 0), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_AlwaysAutoResize);
    const bool expanded = app.expanded.count(chapter.id) > 0;
    if (ImGui::Button(expanded ? "-" : "+", ImVec2(26, 26))) {
      if (expanded) app.expanded.erase(chapter.id); else app.expanded.insert(chapter.id);
    }
    ImGui::SameLine();
    if (ImGui::Selectable(chapter.name.c_str(), false, ImGuiSelectableFlags_AllowOverlap,
                          ImVec2(420, 0))) {
      if (expanded) app.expanded.erase(chapter.id); else app.expanded.insert(chapter.id);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu 单元", chapter.units.size());
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 50);
    ImGui::SetNextItemAllowOverlap();
    if (ImGui::Button("⋯", ImVec2(30, 26))) ImGui::OpenPopup("##chapter_menu");
    if (ImGui::BeginPopup("##chapter_menu")) {
      if (ImGui::MenuItem("新建单元")) app.openModalText(App::ModalKind::AddUnit, "新建单元", "未命名单元", chapter.id);
      if (ImGui::MenuItem("重命名章节")) app.openModalText(App::ModalKind::RenameChapter, "重命名章节", chapter.name, chapter.id);
      if (ImGui::MenuItem("上移章节")) {
        auto it = std::find_if(app.structure.chapters.begin(), app.structure.chapters.end(),
                               [&](const Chapter& c) { return c.id == chapter.id; });
        if (it != app.structure.chapters.begin() && it != app.structure.chapters.end()) {
          std::iter_swap(it, it - 1);
          app.persist();
        }
      }
      if (ImGui::MenuItem("下移章节")) {
        auto it = std::find_if(app.structure.chapters.begin(), app.structure.chapters.end(),
                               [&](const Chapter& c) { return c.id == chapter.id; });
        if (it != app.structure.chapters.end() && it + 1 != app.structure.chapters.end()) {
          std::iter_swap(it, it + 1);
          app.persist();
        }
      }
      ImGui::Separator();
      if (ImGui::MenuItem("删除章节")) app.openModalConfirm(App::ModalKind::ConfirmChapter, "删除章节",
          "确定删除「" + chapter.name + "」及其全部单元/课程吗？", chapter.id);
      ImGui::EndPopup();
    }

    if (expanded) {
      ImGui::Indent(20);
      for (auto& unit : chapter.units) {
        ImGui::PushID(unit.id.c_str());
        if (ImGui::Button("-", ImVec2(22, 22))) {}
        ImGui::SameLine();
        ImGui::TextUnformatted(unit.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%zu 课程", unit.courses.size());
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 70);
        if (ImGui::Button("⋯", ImVec2(28, 22))) ImGui::OpenPopup("##unit_menu");
        if (ImGui::BeginPopup("##unit_menu")) {
          if (ImGui::MenuItem("新建课程")) app.openModalText(App::ModalKind::AddCourse, "新建课程", "未命名课程", chapter.id, unit.id);
          if (ImGui::MenuItem("重命名单元")) app.openModalText(App::ModalKind::RenameUnit, "重命名单元", unit.name, chapter.id, unit.id);
          if (ImGui::MenuItem("上移单元")) {
            auto it = std::find_if(chapter.units.begin(), chapter.units.end(),
                                   [&](const Unit& u) { return u.id == unit.id; });
            if (it != chapter.units.begin() && it != chapter.units.end()) {
              std::iter_swap(it, it - 1);
              app.persist();
            }
          }
          if (ImGui::MenuItem("下移单元")) {
            auto it = std::find_if(chapter.units.begin(), chapter.units.end(),
                                   [&](const Unit& u) { return u.id == unit.id; });
            if (it != chapter.units.end() && it + 1 != chapter.units.end()) {
              std::iter_swap(it, it + 1);
              app.persist();
            }
          }
          ImGui::Separator();
          if (ImGui::MenuItem("删除单元")) app.openModalConfirm(App::ModalKind::ConfirmUnit, "删除单元",
              "确定删除「" + unit.name + "」及其课程吗？", chapter.id, unit.id);
          ImGui::EndPopup();
        }
        ImGui::Indent(18);
        for (auto& course : unit.courses) {
          ImGui::PushID(course.id.c_str());
          if (ImGui::Selectable(("  " + course.name).c_str(), false,
                                ImGuiSelectableFlags_AllowOverlap, ImVec2(390, 0))) {
            app.chapterId = chapter.id;
            app.unitId = unit.id;
            app.courseId = course.id;
            app.screen = App::Screen::Course;
          }
          ImGui::SameLine();
          ImGui::TextDisabled("%zu 题", course.questions.size());
          ImGui::SameLine();
          ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 70);
          if (ImGui::Button("⋯", ImVec2(28, 22))) ImGui::OpenPopup("##course_menu");
          if (ImGui::BeginPopup("##course_menu")) {
            if (ImGui::MenuItem("重命名课程")) app.openModalText(App::ModalKind::RenameCourse, "重命名课程", course.name, chapter.id, unit.id, course.id);
            if (ImGui::MenuItem("上移课程")) {
              auto it = std::find_if(unit.courses.begin(), unit.courses.end(),
                                     [&](const Course& c) { return c.id == course.id; });
              if (it != unit.courses.begin() && it != unit.courses.end()) {
                std::iter_swap(it, it - 1);
                app.persist();
              }
            }
            if (ImGui::MenuItem("下移课程")) {
              auto it = std::find_if(unit.courses.begin(), unit.courses.end(),
                                     [&](const Course& c) { return c.id == course.id; });
              if (it != unit.courses.end() && it + 1 != unit.courses.end()) {
                std::iter_swap(it, it + 1);
                app.persist();
              }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("删除课程")) app.openModalConfirm(App::ModalKind::ConfirmCourse, "删除课程",
                "确定删除「" + course.name + "」及其题目吗？", chapter.id, unit.id, course.id);
            ImGui::EndPopup();
          }
          ImGui::PopID();
        }
        ImGui::Unindent(18);
        ImGui::PopID();
      }
      if (chapter.units.empty()) ImGui::TextDisabled("还没有单元");
      ImGui::Unindent(20);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

std::string questionTypeLabel(const std::string& type) {
  if (type == "arrange") return "词块组句";
  if (type == "match") return "配对";
  if (type == "type") return "输入翻译";
  if (type == "listen") return "听音选择";
  if (type == "card") return "新知卡片";
  if (type == "reading") return "阅读短文";
  if (type == "cloze") return "选词填空";
  if (type == "dialog") return "选择对话";
  if (type == "custom") return "自定义题型";
  return "选择正确翻译";
}

static std::string questionLabel(const Question& question) {
  if (question.type == "custom" && !question.customLabel.empty()) {
    return question.customLabel;
  }
  return questionTypeLabel(question.type);
}

static int clozeBlankCount(const std::string& text) {
  int count = 0;
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '{') {
      std::size_t j = i + 1;
      while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
      if (j < text.size() && text[j] == '}') {
        ++count;
        i = j + 1;
        continue;
      }
    }
    ++i;
  }
  return count;
}

static std::vector<std::string> clozeSplit(const std::string& text) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '{') {
      std::size_t j = i + 1;
      while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
      if (j < text.size() && text[j] == '}') {
        parts.push_back(text.substr(start, i - start));
        start = j + 1;
        i = j + 1;
        continue;
      }
    }
    ++i;
  }
  parts.push_back(text.substr(start));
  return parts;
}

void renderQuestionEditor(App& app) {
  Course* course = app.selectedCourse();
  if (!course) { ImGui::TextDisabled("课程不存在"); return; }
  if (ImGui::Button("← 课程", ImVec2(100, 30))) app.screen = App::Screen::Course;
  ImGui::SameLine();
  ImGui::TextDisabled("%s / %s", course->name.c_str(),
                      questionLabel(app.editQuestion).c_str());
  ImGui::Spacing();
  pageTitle("QUESTION", app.questionIsNew ? "新建题目" : "编辑题目",
            app.questionIsNew ? "尚未写入 structure.json" : "修改后点击保存");
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 140;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("保存题目##question_save_top", ImVec2(120, 34))) app.saveQuestion();
  ImGui::Spacing();
  if (ImGui::Button("编辑##question_edit_tab", ImVec2(160, 34))) app.questionPreviewMode = false;
  ImGui::SameLine();
  if (ImGui::Button("文本效果预览##question_preview_tab", ImVec2(200, 34))) app.questionPreviewMode = true;
  ImGui::Spacing();
  if (app.questionPreviewMode) {
    auto field = [&](const std::string& label, const std::string& source) {
      if (source.empty()) return;
      ImGui::TextDisabled("%s", label.c_str());
      drawRichText(app, source);
    };
    drawRichText(app, "#<title#1#文本效果预览#>");
    field("句子", app.editQuestion.sentence);
    field("题干", app.editQuestion.prompt);
    field("解析", app.explainInput);
    for (const auto& entry : app.tokenTexts) field("字段 " + entry.first, entry.second);
    field("卡片词形", app.cardWordInput);
    field("卡片释义", app.cardDefInput);
    field("卡片说明", app.cardDetailInput);
    for (const auto& example : app.editQuestion.card.examples) {
      field("例句", example.l);
      field("例句翻译", example.z);
    }
    if (ImGui::Button("返回编辑##question_preview_back", ImVec2(140, 34))) {
      app.questionPreviewMode = false;
    }
    return;
  }
  int typeIndex = app.editQuestion.type == "arrange" ? 1
                  : app.editQuestion.type == "match" ? 2
                  : app.editQuestion.type == "type" ? 3
                  : app.editQuestion.type == "listen" ? 4
                  : app.editQuestion.type == "card" ? 5
                  : app.editQuestion.type == "dialog" ? 6
                  : app.editQuestion.type == "reading" ? 7
                  : app.editQuestion.type == "cloze" ? 8
                  : app.editQuestion.type == "custom" ? 9 : 0;
  ImGui::SetNextItemWidth(220);
  if (ImGui::Combo("题型##question_type", &typeIndex, "选择正确翻译\0词块组句\0配对\0输入翻译\0听音选择\0新知卡片\0选择对话\0阅读短文\0选词填空\0自定义题型\0")) {
    app.editQuestion.type = typeIndex == 1 ? "arrange" : typeIndex == 2 ? "match"
                             : typeIndex == 3 ? "type" : typeIndex == 4 ? "listen"
                             : typeIndex == 5 ? "card" : typeIndex == 6 ? "dialog"
                             : typeIndex == 7 ? "reading"
                             : typeIndex == 8 ? "cloze"
                             : typeIndex == 9 ? "custom"
                             : "translation_choice";
    app.questionDirty = true;
    if (typeIndex == 2 && app.editQuestion.pairs.empty()) {
      app.editQuestion.pairs.push_back({"", ""});
      app.editQuestion.pairs.push_back({"", ""});
    }
    if (typeIndex == 1 && app.editQuestion.blocks.empty()) {
      app.editQuestion.blocks.push_back({Store::newUuid(), "", false, ""});
      app.editQuestion.blocks.push_back({Store::newUuid(), "", false, ""});
    }
  }
  app.drawQuestionImageEditor();
  ImGui::TextUnformatted("解析（答完后显示）");
  if (drawRichAutoMultiline("##question_explain", app.explainInput,
                            sizeof(app.explainInput), 3)) {
    app.questionDirty = true;
  }
  if (app.editQuestion.type == "cloze") {
    ImGui::TextUnformatted("填空正文（用 {} 标记空格）");
    if (drawRichAutoMultiline("##cloze_text", app.clozeTextInput,
                              sizeof(app.clozeTextInput), 4)) app.questionDirty = true;
    ImGui::TextUnformatted("问题/题干（可选）");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##cloze_prompt", app.clozePromptInput, sizeof(app.clozePromptInput), 2)) app.questionDirty = true;
    if (ImGui::Button("题干选词##cloze_prompt_pick", ImVec2(100, 26))) {
      app.pickerForClozeWord = true;
      app.pickerForChoiceOption = false;
      app.pickerForMatchSide = false;
      app.pickerForListenOption = false;
      app.pickerForListenAudio = false;
      app.pickerForTypePrompt = false;
      app.pickerForBlocks = false;
      app.pickerForQuestion = false;
      app.clozePickIndex = -1;
      app.pickerSelected.clear();
      app.pickerOpen = true;
    }
    app.drawTokenField("cloze:prompt", app.clozePromptItems, app.clozePromptInput,
                       sizeof(app.clozePromptInput), false);
    const int blanks = clozeBlankCount(app.clozeTextInput);
    ImGui::Text("当前空格数：%d", blanks);
    for (int i = 0; i < 4; ++i) {
      ImGui::PushID(i + 18000);
      while (app.clozeCandidateItems.size() < 4) app.clozeCandidateItems.push_back({});
      app.drawTokenField("cloze:" + std::to_string(i), app.clozeCandidateItems[i],
                         app.clozeOptionsInput[i], sizeof(app.clozeOptionsInput[i]), false);
      ImGui::SameLine();
      if (ImGui::Checkbox("正确词", &app.clozeChecks[i])) app.questionDirty = true;
      ImGui::SameLine();
      if (ImGui::Button("选词##cloze_opt_pick", ImVec2(64, 0))) {
        app.pickerForClozeWord = true;
        app.pickerForChoiceOption = false;
        app.pickerForMatchSide = false;
        app.pickerForListenOption = false;
        app.pickerForListenAudio = false;
        app.pickerForTypePrompt = false;
        app.pickerForBlocks = false;
        app.pickerForQuestion = false;
        app.clozePickIndex = i;
        app.pickerSelected.clear();
        app.pickerOpen = true;
      }
      ImGui::PopID();

    }
    if (ImGui::Button("保存题目##cloze_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "reading") {
    ImGui::TextUnformatted("短文正文（可换行）");
    if (drawRichAutoMultiline("##reading_passage", app.readingPassageInput,
                              sizeof(app.readingPassageInput), 5)) app.questionDirty = true;
    ImGui::TextUnformatted("作答方式");
    if (ImGui::Combo("##reading_mode", &app.readingMode, "选项\0输入答案\0")) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("问题/题干（可选）");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##reading_prompt", app.readingPromptInput,
                         sizeof(app.readingPromptInput))) app.questionDirty = true;
    if (app.readingMode == 1) {
      ImGui::TextUnformatted("可接受答案（一行一个）");
      if (ImGui::InputTextMultiline("##reading_answers", app.typeAnswersInput,
                                    sizeof(app.typeAnswersInput), ImVec2(-1, 80))) {
        app.questionDirty = true;
      }
      ImGui::Checkbox("忽略大小写", &app.editQuestion.ignoreCase);
      ImGui::SameLine();
      ImGui::Checkbox("忽略空格与标点", &app.editQuestion.ignoreSpace);
      ImGui::SameLine();
      ImGui::Checkbox("自动识别拼写相近（差 1 字母）", &app.editQuestion.near);
    } else {
      ImGui::TextUnformatted("四个选项（唯一正确答案）");
      for (int i = 0; i < 4; ++i) {
        ImGui::PushID(7800 + i);
        while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
        app.drawTokenField("choice:" + std::to_string(i),
                           app.editQuestion.optionItems[i], app.questionOptions[i],
                           sizeof(app.questionOptions[i]), true);
        ImGui::SameLine();
        if (ImGui::Button("选词##reading_option_pick", ImVec2(64, 0))) {
          app.pickerForChoiceOption = true;
          app.pickerForListenOption = false;
          app.pickerForListenAudio = false;
          app.pickerForTypePrompt = false;
          app.pickerForBlocks = false;
          app.pickerForQuestion = false;
          app.pickerForMatchSide = false;
          app.choiceOptionPickIndex = i;
          app.pickerSelected.clear();
          app.pickerOpen = true;
        }
        ImGui::SameLine();
        bool correct = app.questionCorrectIndex == i;
        if (ImGui::RadioButton("正确答案", correct)) {
          app.questionCorrectIndex = i;
          app.questionDirty = true;
        }
        if (correct) {
          ImGui::SameLine();
          ImGui::TextColored(ImVec4(0.2f, 0.6f, 0.3f, 1), "✓");
        }
        while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
        auto& items = app.editQuestion.optionItems[i];
        app.drawOptionImageEditor(i);
        ImGui::PopID();
      }
    }
    if (ImGui::Button("保存题目##reading_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "card") {
    ImGui::TextUnformatted("词形");
    ImGui::SetNextItemWidth(-1);
    if (drawAutoMultiline("##card_word", app.cardWordInput, sizeof(app.cardWordInput))) {
      app.questionDirty = true;
      if (!app.editQuestion.card.wordVocabId.empty() && app.vocabulary) {
        const VocabEntry* wordEntry = app.vocabulary->find(app.editQuestion.card.wordVocabId);
        if (!wordEntry || wordEntry->type != "image" ||
            app.vocabWordMirror(*wordEntry) != app.cardWordInput) {
          app.editQuestion.card.wordVocabId.clear();
        }
      }
    }
    if (!app.editQuestion.card.wordVocabId.empty() && app.vocabulary) {
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.id != app.editQuestion.card.wordVocabId || entry.type != "image") continue;
        SDL_Texture* texture = textureForImage(app.renderer,
            app.currentProjectDirectory() / pathFromUtf8(entry.image), app.imageTextures);
        if (texture) {
          float h = 32.0f;
          float w = h * static_cast<float>(std::max(1, entry.imageWidth)) /
                    static_cast<float>(std::max(1, entry.imageHeight));
          ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(w, h));
        }
        break;
      }
    }
    ImGui::TextUnformatted("发音");
    ImGui::SetNextItemWidth(-1);
    if (drawAutoMultiline("##card_pron", app.cardPronInput, sizeof(app.cardPronInput))) app.questionDirty = true;
    ImGui::TextUnformatted("释义");
    if (drawRichAutoMultiline("##card_def", app.cardDefInput, sizeof(app.cardDefInput), 3)) app.questionDirty = true;
    ImGui::TextUnformatted("补充说明");
    if (drawRichAutoMultiline("##card_detail", app.cardDetailInput, sizeof(app.cardDetailInput), 3)) app.questionDirty = true;
    if (ImGui::Button("从词库生成卡片##card_pick", ImVec2(160, 28))) {
      app.pickerForCardWord = true;
      app.pickerForListenOption = false;
      app.pickerForTypePrompt = false;
      app.pickerForListenAudio = false;
      app.pickerSelected.clear();
      app.pickerOpen = true;
    }
    for (std::size_t i = 0; i < app.editQuestion.card.examples.size(); ++i) {
      auto& ex = app.editQuestion.card.examples[i];
      ImGui::PushID(static_cast<int>(i) + 16000);
      char l[512]; char z[512];
      std::snprintf(l, sizeof(l), "%s", ex.l.c_str());
      std::snprintf(z, sizeof(z), "%s", ex.z.c_str());
      ImGui::SetNextItemWidth(360);
      if (drawRichAutoMultiline("##card_ex_l", l, sizeof(l))) { ex.l = l; app.questionDirty = true; }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(360);
      if (drawRichAutoMultiline("##card_ex_z", z, sizeof(z))) { ex.z = z; app.questionDirty = true; }
      ImGui::SameLine();
      if (ImGui::Button("×##card_ex_del", ImVec2(26, 22))) {
        app.editQuestion.card.examples.erase(app.editQuestion.card.examples.begin() + i);
        app.questionDirty = true; ImGui::PopID(); break;
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 例句##card_ex_add", ImVec2(100, 26))) {
      app.editQuestion.card.examples.push_back({});
      app.questionDirty = true;
    }
    ImGui::Separator();
    ImGui::TextUnformatted("句子（#<编码> 表示词汇）");
    app.drawTokenField("sentence", app.sentenceTokenItems, app.sentenceTokenMirror,
                       sizeof(app.sentenceTokenMirror), false);
    if (app.tokenErrors.find("sentence") == app.tokenErrors.end()) {
      app.syncSentenceFromTokenItems();
    }
    if (ImGui::Button("选择词汇##card_sentence_pick", ImVec2(110, 30))) {
      app.openQuestionPicker();
    }
    ImGui::SameLine();
    if (ImGui::Button("插入标点##card_sentence_punct", ImVec2(100, 30))) {
      ImGui::OpenPopup("##card_sentence_punct");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("插入光标位置；只用于编辑，不影响卡片学习展示。");
    if (ImGui::BeginPopup("##card_sentence_punct")) {
      const char* marks[] = {"，", "。", "、", "？", "！", "；", "：", "“", "”", "（", "）", "…", "—", "/"};
      for (const char* mark : marks) {
        if (ImGui::Button(mark, ImVec2(38, 28))) {
          app.insertTextIntoTokenField("sentence", mark, app.sentenceTokenItems,
                                       app.sentenceTokenMirror,
                                       sizeof(app.sentenceTokenMirror));
          app.syncSentenceFromTokenItems();
          ImGui::CloseCurrentPopup();
        }
        if (mark != marks[13]) ImGui::SameLine();
      }
      ImGui::EndPopup();
    }
    if (ImGui::Button("保存题目##card_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "dialog") {
    ImGui::TextUnformatted("题干/提示");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##dialog_prompt",
                                 app.arrangePromptInput, sizeof(app.arrangePromptInput))) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("对话台词（留空 = 待补全）");
    for (std::size_t i = 0; i < app.editQuestion.lines.size(); ++i) {
      auto& line = app.editQuestion.lines[i];
      ImGui::PushID(static_cast<int>(i) + 17000);
      char who[128];
      char text[512];
      std::snprintf(who, sizeof(who), "%s", line.who.c_str());
      std::snprintf(text, sizeof(text), "%s", line.text.c_str());
      ImGui::SetNextItemWidth(110);
      if (drawAutoMultiline("##dialog_who", who, sizeof(who))) {
        line.who = who;
        app.questionDirty = true;
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(430);
      if (drawRichAutoMultiline("##dialog_text", text,
                                   sizeof(text), 1, 430.0f)) {
        line.text = text;
        app.questionDirty = true;
      }
      ImGui::SameLine();
      if (ImGui::Button("×##dialog_line_del", ImVec2(28, 24))) {
        app.editQuestion.lines.erase(app.editQuestion.lines.begin() + i);
        app.questionDirty = true;
        ImGui::PopID();
        break;
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 台词##dialog_line_add", ImVec2(100, 26))) {
      app.editQuestion.lines.push_back({"", ""});
      app.questionDirty = true;
    }
    ImGui::Separator();
    ImGui::TextUnformatted("四个选项（唯一正确答案）");
    for (int i = 0; i < 4; ++i) {
      ImGui::PushID(7600 + i);
      while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
      app.drawTokenField("choice:" + std::to_string(i),
                         app.editQuestion.optionItems[i], app.questionOptions[i],
                         sizeof(app.questionOptions[i]), true);
      ImGui::SameLine();
      if (ImGui::Button("选词##dialog_option_pick", ImVec2(64, 0))) {
        app.pickerForChoiceOption = true;
        app.pickerForListenOption = false;
        app.pickerForListenAudio = false;
        app.pickerForTypePrompt = false;
        app.pickerForBlocks = false;
        app.pickerForQuestion = false;
        app.pickerForMatchSide = false;
        app.choiceOptionPickIndex = i;
        app.pickerSelected.clear();
        app.pickerOpen = true;
      }
      ImGui::SameLine();
      bool correct = app.questionCorrectIndex == i;
      if (ImGui::RadioButton("正确答案", correct)) {
        app.questionCorrectIndex = i;
        app.questionDirty = true;
      }
      if (correct) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.2f, 0.6f, 0.3f, 1), "✓");
      }
      while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
      auto& items = app.editQuestion.optionItems[i];
      app.drawOptionImageEditor(i);
      ImGui::PopID();
    }
    if (ImGui::Button("保存题目##dialog_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "listen") {
    ImGui::TextUnformatted("题干/说明（可选）");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##listen_prompt",
                                 app.arrangePromptInput, sizeof(app.arrangePromptInput))) {
      app.questionDirty = true;
    }
    ImGui::Separator();
    ImGui::TextUnformatted("朗读文本（TTS；音频缺失时使用，留空则用题干）");
    ImGui::SetNextItemWidth(-1);
    if (drawAutoMultiline("##listen_tts",
                                 app.ttsTextInput, sizeof(app.ttsTextInput))) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("朗读语言（BCP-47，留空用项目设置）");
    ImGui::SetNextItemWidth(-260);
    if (drawAutoMultiline("##listen_tts_lang",
                                 app.ttsLangInput, sizeof(app.ttsLangInput))) {
      app.questionDirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("TTS 试听##listen_tts_preview", ImVec2(120, 28))) {
      std::string text = trimCopy(app.ttsTextInput);
      if (text.empty()) text = trimCopy(app.arrangePromptInput);
      app.playTtsText(text, resolveTtsLang(app.ttsLangInput, app.projectTtsLang()));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("项目默认 %s · rate 0.85", app.projectTtsLang().c_str());
    ImGui::Separator();
    ImGui::Text("音频：%s  %lld..%lld", app.editQuestion.audio.c_str(),
                static_cast<long long>(app.editQuestion.audioStart),
                static_cast<long long>(app.editQuestion.audioEnd));
    if (app.recording) {
      if (ImGui::Button("停止录制##listen_rec", ImVec2(110, 28))) app.stopRecording();
    } else if (ImGui::Button("录制##listen_rec", ImVec2(110, 28))) {
      app.startRecording();
    }
    ImGui::SameLine();
    if (ImGui::Button("播放##listen_play", ImVec2(90, 28))) {
      app.playAudioFile(app.editQuestion.audio, static_cast<int>(app.editQuestion.audioStart),
                        static_cast<int>(app.editQuestion.audioEnd));
    }
    ImGui::SameLine();
    if (ImGui::Button("移除##listen_remove", ImVec2(90, 28))) {
      app.editQuestion.audio.clear();
      app.editQuestion.audioDuration = 0;
      app.editQuestion.audioStart = 0;
      app.editQuestion.audioEnd = 0;
      app.questionDirty = true;
    }
    int listenDuration = static_cast<int>(app.editQuestion.audioDuration);
    int listenStart = static_cast<int>(app.editQuestion.audioStart);
    int listenEnd = static_cast<int>(app.editQuestion.audioEnd > 0
                                        ? app.editQuestion.audioEnd : listenDuration);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("开始##listen_start", &listenStart, 0, std::max(0, listenDuration))) {
      app.editQuestion.audioStart = listenStart; app.questionDirty = true;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("结束##listen_end", &listenEnd, 0, std::max(0, listenDuration))) {
      app.editQuestion.audioEnd = std::max<long long>(listenEnd,
          app.editQuestion.audioStart + 100);
      app.questionDirty = true;
    }
    if (ImGui::Button("从词汇示例音频选择##listen_audio", ImVec2(200, 28))) {
      app.pickerForListenAudio = true;
      app.pickerForListenOption = false;
      app.pickerForQuestion = false;
      app.pickerForBlocks = false;
      app.pickerForTypePrompt = false;
      app.pickerSelected.clear();
      app.pickerOpen = true;
    }
    ImGui::TextUnformatted("四个选项（选择正确项）");
    for (int i = 0; i < 4; ++i) {
      ImGui::PushID(i);
      while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
      app.drawTokenField("listen:" + std::to_string(i),
                         app.editQuestion.optionItems[i], app.questionOptions[i],
                         sizeof(app.questionOptions[i]), true);
      ImGui::SameLine();
      if (ImGui::Button("选词##listen_option_pick", ImVec2(64, 0))) {
        app.pickerForListenOption = true;
        app.pickerForListenAudio = false;
        app.pickerForTypePrompt = false;
        app.pickerForBlocks = false;
        app.pickerForQuestion = false;
        app.listenOptionPickIndex = i;
        app.pickerSelected.clear();
        app.pickerOpen = true;
      }
      ImGui::SameLine();
      ImGui::RadioButton("正确", &app.questionCorrectIndex, i);
      while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
      auto& items = app.editQuestion.optionItems[i];
      app.drawOptionImageEditor(i);
      ImGui::PopID();
    }
    if (ImGui::Button("保存题目##listen_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "type") {
    ImGui::TextUnformatted("题干/要翻译的内容（#<编码> 表示词汇）");
    app.drawTokenField("type:prompt", app.editQuestion.promptItems,
                       app.arrangePromptInput, sizeof(app.arrangePromptInput), false);
    if (ImGui::Button("从词库选词##type_pick", ImVec2(120, 28))) app.openTypePromptPicker();
    ImGui::NewLine();
    ImGui::TextUnformatted("可接受答案（一行一个）");
    if (ImGui::InputTextMultiline("##type_answers", app.typeAnswersInput,
                                  sizeof(app.typeAnswersInput), ImVec2(-1, 100))) {
      app.questionDirty = true;
    }
    if (ImGui::Button("清空答案##type_clear_answers", ImVec2(110, 28))) {
      app.typeAnswersInput[0] = '\0';
      app.questionDirty = true;
    }
    bool ignoreCase = app.editQuestion.ignoreCase;
    bool ignoreSpace = app.editQuestion.ignoreSpace;
    bool near = app.editQuestion.near;
    if (ImGui::Checkbox("忽略大小写", &ignoreCase)) { app.editQuestion.ignoreCase = ignoreCase; app.questionDirty = true; }
    if (ImGui::Checkbox("忽略空格与标点", &ignoreSpace)) { app.editQuestion.ignoreSpace = ignoreSpace; app.questionDirty = true; }
    if (ImGui::Checkbox("自动识别拼写相近（差 1 字母）", &near)) { app.editQuestion.near = near; app.questionDirty = true; }
    ImGui::TextUnformatted("差一点提示");
    for (std::size_t i = 0; i < app.editQuestion.warn.size(); ++i) {
      auto& rule = app.editQuestion.warn[i];
      ImGui::PushID(static_cast<int>(i) + 7000);
      char match[256];
      char hint[512];
      std::snprintf(match, sizeof(match), "%s", rule.match.c_str());
      std::snprintf(hint, sizeof(hint), "%s", rule.text.c_str());
      ImGui::SetNextItemWidth(180);
      if (drawAutoMultiline("##warn_match", match, sizeof(match))) {
        rule.match = match; app.questionDirty = true;
      }
      ImGui::SameLine();
      int kind = rule.kind == "has" ? 1 : 0;
      ImGui::SetNextItemWidth(120);
      if (ImGui::Combo("##warn_kind", &kind, "eq\0has\0")) {
        rule.kind = kind == 1 ? "has" : "eq"; app.questionDirty = true;
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(260);
      if (drawAutoMultiline("##warn_text", hint, sizeof(hint))) {
        rule.text = hint; app.questionDirty = true;
      }
      ImGui::SameLine();
      if (ImGui::Button("×##warn_del", ImVec2(28, 24))) {
        app.editQuestion.warn.erase(app.editQuestion.warn.begin() + i);
        app.questionDirty = true;
        ImGui::PopID();
        break;
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 添加差一点提示", ImVec2(160, 28))) {
      app.editQuestion.warn.push_back({"", "eq", ""});
      app.questionDirty = true;
    }
    if (ImGui::Button("保存题目##type_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "match") {
    ImGui::TextUnformatted("配对说明/题干（可选）");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##match_prompt",
                                 app.arrangePromptInput, sizeof(app.arrangePromptInput))) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("配对列表（左=词形，右=释义）");
    for (std::size_t i = 0; i < app.editQuestion.pairs.size(); ++i) {
      auto& pair = app.editQuestion.pairs[i];
      ImGui::PushID(static_cast<int>(i));
      char left[4096];
      char right[4096];
      std::snprintf(left, sizeof(left), "%s", pair.left.c_str());
      std::snprintf(right, sizeof(right), "%s", pair.right.c_str());
      app.drawTokenField("match:" + std::to_string(i) + ":l", pair.leftItems,
                         left, sizeof(left), false);
      pair.left = left;
      ImGui::SameLine();
      if (ImGui::Button("选词左##match_pick_l", ImVec2(60, 0))) {
        app.pickerForMatchSide = true;
        app.pickerForChoiceOption = false;
        app.pickerForListenOption = false;
        app.pickerForListenAudio = false;
        app.pickerForTypePrompt = false;
        app.pickerForBlocks = false;
        app.pickerForQuestion = false;
        app.matchPickPair = static_cast<int>(i);
        app.matchPickSide = "l";
        app.pickerSelected.clear();
        app.pickerOpen = true;
      }
      ImGui::SameLine();
      app.drawTokenField("match:" + std::to_string(i) + ":r", pair.rightItems,
                         right, sizeof(right), false);
      pair.right = right;
      ImGui::SameLine();
      if (ImGui::Button("选词右##match_pick_r", ImVec2(60, 0))) {
        app.pickerForMatchSide = true;
        app.pickerForChoiceOption = false;
        app.pickerForListenOption = false;
        app.pickerForListenAudio = false;
        app.pickerForTypePrompt = false;
        app.pickerForBlocks = false;
        app.pickerForQuestion = false;
        app.matchPickPair = static_cast<int>(i);
        app.matchPickSide = "r";
        app.pickerSelected.clear();
        app.pickerOpen = true;
      }
      ImGui::SameLine();
      if (ImGui::Button("×##pair_del", ImVec2(28, 24))) {
        app.editQuestion.pairs.erase(app.editQuestion.pairs.begin() + i);
        app.questionDirty = true;
        ImGui::PopID();
        break;
      }
      ImGui::NewLine();
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 添加配对##match_add", ImVec2(130, 28))) {
      app.editQuestion.pairs.push_back({"", ""});
      app.questionDirty = true;
    }
    ImGui::Spacing();
    if (ImGui::Button("保存题目##match_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "custom") {
    ImGui::TextUnformatted("自定义题型名称（必填）");
    ImGui::SetNextItemWidth(-1);
    if (drawAutoMultiline("##custom_label", app.customLabelInput,
                                 sizeof(app.customLabelInput))) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("正文 / 讲解（可留空）");
    if (drawRichAutoMultiline("##custom_body", app.customBodyInput,
                              sizeof(app.customBodyInput), 4)) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("问题/题干（可选）");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##custom_prompt", app.customPromptInput,
                         sizeof(app.customPromptInput))) {
      app.questionDirty = true;
    }
    int customModeIndex = app.editQuestion.customMode == "type" ? 1
                          : app.editQuestion.customMode == "blocks" ? 2
                          : app.editQuestion.customMode == "none" ? 3 : 0;
    ImGui::TextUnformatted("作答方式");
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("##custom_mode", &customModeIndex,
                     "选项\0输入答案\0词块组句\0不作答（讲解页）\0")) {
      app.editQuestion.customMode = customModeIndex == 1 ? "type"
          : customModeIndex == 2 ? "blocks" : customModeIndex == 3 ? "none" : "choice";
      app.questionDirty = true;
    }
    if (app.editQuestion.customMode == "choice") {
      ImGui::TextUnformatted("四个选项（唯一正确答案）");
      for (int i = 0; i < 4; ++i) {
        ImGui::PushID(9200 + i);
        while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
        app.drawTokenField("choice:" + std::to_string(i),
                           app.editQuestion.optionItems[i], app.questionOptions[i],
                           sizeof(app.questionOptions[i]), true);
        ImGui::SameLine();
        if (ImGui::Button("选词##custom_option_pick", ImVec2(64, 0))) {
          app.pickerForChoiceOption = true;
          app.pickerForClozeWord = false;
          app.pickerForMatchSide = false;
          app.pickerForListenOption = false;
          app.pickerForListenAudio = false;
          app.pickerForTypePrompt = false;
          app.pickerForBlocks = false;
          app.pickerForQuestion = false;
          app.choiceOptionPickIndex = i;
          app.pickerSelected.clear();
          app.pickerOpen = true;
        }
        ImGui::SameLine();
        const bool correct = app.questionCorrectIndex == i;
        if (ImGui::RadioButton("正确答案", correct)) {
          app.questionCorrectIndex = i;
          app.questionDirty = true;
        }
        while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
        app.drawTokenField("choice:" + std::to_string(i),
                           app.editQuestion.optionItems[i], app.questionOptions[i],
                           sizeof(app.questionOptions[i]), true);
        app.drawOptionImageEditor(i);
        ImGui::PopID();
      }
    } else if (app.editQuestion.customMode == "type") {
      ImGui::TextUnformatted("可接受答案（一行一个）");
      if (ImGui::InputTextMultiline("##custom_answers", app.typeAnswersInput,
                                    sizeof(app.typeAnswersInput), ImVec2(-1, 100))) {
        app.questionDirty = true;
      }
      ImGui::Checkbox("忽略大小写", &app.editQuestion.ignoreCase);
      ImGui::SameLine();
      ImGui::Checkbox("忽略空格与标点", &app.editQuestion.ignoreSpace);
      ImGui::SameLine();
      ImGui::Checkbox("自动识别拼写相近（差 1 字母）", &app.editQuestion.near);
    } else if (app.editQuestion.customMode == "blocks") {
      ImGui::TextUnformatted("词块池（勾选=正确词块，按词块顺序判题）");
      for (std::size_t i = 0; i < app.editQuestion.blocks.size(); ++i) {
        auto& block = app.editQuestion.blocks[i];
        ImGui::PushID(static_cast<int>(i) + 30000);
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", block.text.c_str());
        if (drawAutoMultiline("##custom_block", buffer, sizeof(buffer), 1)) {
          block.text = buffer;
          app.questionDirty = true;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("正确", &block.ok)) app.questionDirty = true;
        ImGui::SameLine();
        if (ImGui::Button("×##custom_block_del", ImVec2(28, 24))) {
          app.editQuestion.blocks.erase(app.editQuestion.blocks.begin() + i);
          app.questionDirty = true;
          ImGui::PopID();
          break;
        }
        ImGui::PopID();
      }
      if (ImGui::Button("＋ 从词汇选择##custom_block_add", ImVec2(150, 28))) {
        app.openArrangeBlockPicker();
      }
    } else {
      ImGui::TextDisabled("这一页没有需要作答的内容；学习模式下显示「继续」。");
    }
    ImGui::Spacing();
    if (ImGui::Button("保存题目##custom_save", ImVec2(120, 34))) app.saveQuestion();
    return;
  }
  if (app.editQuestion.type == "arrange") {
    ImGui::TextUnformatted("题干/释义（必填）");
    ImGui::SetNextItemWidth(-1);
    if (drawRichAutoMultiline("##arrange_prompt",
                                 app.arrangePromptInput, sizeof(app.arrangePromptInput))) {
      app.questionDirty = true;
    }
    ImGui::TextUnformatted("词块池（顺序仅用于答案编辑）");
    for (std::size_t i = 0; i < app.editQuestion.blocks.size(); ++i) {
      auto& block = app.editQuestion.blocks[i];
      ImGui::PushID(static_cast<int>(i));
      if (app.vocabulary && !block.vocabId.empty()) {
        const VocabEntry* blockEntry = app.vocabulary->find(block.vocabId);
        if (blockEntry && blockEntry->type == "image") {
          SDL_Texture* texture = textureForImage(
              app.renderer, app.currentProjectDirectory() / pathFromUtf8(blockEntry->image),
              app.imageTextures);
          if (texture) {
            ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(26, 26));
          } else {
            ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失〕");
          }
          ImGui::SameLine();
        }
      }
      char buffer[256];
      std::snprintf(buffer, sizeof(buffer), "%s", block.text.c_str());
      ImGui::SetNextItemWidth(360);
      if (drawAutoMultiline("##block", buffer, sizeof(buffer))) {
        block.text = buffer;
        app.questionDirty = true;
      }
      ImGui::SameLine();
      if (ImGui::Button("↑##block_up", ImVec2(28, 24)) && i > 0) {
        std::swap(app.editQuestion.blocks[i], app.editQuestion.blocks[i - 1]);
        app.questionDirty = true;
      }
      ImGui::SameLine();
      if (ImGui::Button("×##block_del", ImVec2(28, 24))) {
        app.editQuestion.blocks.erase(app.editQuestion.blocks.begin() + i);
        app.questionDirty = true;
        ImGui::PopID();
        break;
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 从词汇选择##arrange_add", ImVec2(150, 28))) {
      app.openArrangeBlockPicker();
    }
    ImGui::TextUnformatted("答案列表");
    for (std::size_t a = 0; a < app.editQuestion.answers.size(); ++a) {
      std::string line = "答案 " + std::to_string(a + 1) + "：";
      for (const auto& id : app.editQuestion.answers[a]) {
        for (const auto& block : app.editQuestion.blocks) {
          if (block.id == id) line += " " + block.text;
        }
      }
      ImGui::PushID(static_cast<int>(a));
      ImGui::TextUnformatted(line.c_str());
      ImGui::SameLine();
      if (ImGui::Button("编辑答案", ImVec2(90, 24))) app.openAnswerDialog(static_cast<int>(a));
      ImGui::SameLine();
      if (ImGui::Button("删除答案", ImVec2(90, 24))) {
        app.editQuestion.answers.erase(app.editQuestion.answers.begin() + a);
        app.questionDirty = true;
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 添加答案##arrange_answer", ImVec2(130, 28))) app.openAnswerDialog(-1);
    app.renderAnswerDialog();
    if (app.editQuestion.blocks.empty()) {
      ImGui::TextDisabled("至少添加 2 个正确词块");
    }
    return;
  }
  ImGui::TextUnformatted("句子（#<编码> 表示词汇）");
  app.drawTokenField("sentence", app.sentenceTokenItems, app.sentenceTokenMirror,
                     sizeof(app.sentenceTokenMirror), false);
  if (app.tokenErrors.find("sentence") == app.tokenErrors.end()) {
    app.syncSentenceFromTokenItems();
  }
  if (ImGui::Button("选择词汇", ImVec2(110, 30))) app.openQuestionPicker();
  ImGui::SameLine();
  if (ImGui::Button("插入标点", ImVec2(100, 30))) ImGui::OpenPopup("##question_punct");
  ImGui::SameLine();
  ImGui::TextDisabled("插入光标位置；单个词也可成题。");
  if (ImGui::BeginPopup("##question_punct")) {
    const char* marks[] = {"，", "。", "、", "？", "！", "；", "：", "“", "”", "（", "）", "…", "—", "/"};
    for (const char* mark : marks) {
      if (ImGui::Button(mark, ImVec2(38, 28))) {
        app.insertTextIntoTokenField("sentence", mark, app.sentenceTokenItems,
                                     app.sentenceTokenMirror,
                                     sizeof(app.sentenceTokenMirror));
        app.syncSentenceFromTokenItems();
        ImGui::CloseCurrentPopup();
      }
      if (mark != marks[13]) ImGui::SameLine();
    }
    ImGui::EndPopup();
  }
  ImGui::Separator();
  ImGui::TextUnformatted("整句录音");
  if (app.editQuestion.audio.empty()) {
    ImGui::TextDisabled("尚未录制整句音频。");
    if (ImGui::Button(app.recording ? "停止录制" : "录制", ImVec2(100, 30))) {
      if (app.recording) app.stopRecording(); else app.startRecording();
    }
  } else {
    int duration = static_cast<int>(app.editQuestion.audioDuration);
    ImGui::TextDisabled("%s · %s", app.editQuestion.audio.c_str(),
                        formatDuration(duration).c_str());
    int startMs = static_cast<int>(std::max(0LL, app.editQuestion.audioStart));
    int endMs = static_cast<int>(app.editQuestion.audioEnd <= 0
                                     ? duration : app.editQuestion.audioEnd);
    if (ImGui::Button("播放", ImVec2(80, 30))) {
      app.playAudioFile(app.editQuestion.audio, startMs, endMs);
    }
    ImGui::SameLine();
    if (ImGui::Button("重录", ImVec2(80, 30))) {
      if (app.recording) app.stopRecording(); else app.startRecording();
    }
    ImGui::SameLine();
    if (ImGui::Button("移除", ImVec2(80, 30))) {
      app.editQuestion.audio.clear();
      app.editQuestion.audioDuration = 0;
      app.editQuestion.audioStart = 0;
      app.editQuestion.audioEnd = 0;
      app.questionDirty = true;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("开始", &startMs, 0, std::max(0, duration))) {
      app.editQuestion.audioStart = std::min<long long>(startMs,
          std::max<long long>(0, endMs - 100));
      app.questionDirty = true;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("结束", &endMs, 0, std::max(0, duration))) {
      app.editQuestion.audioEnd = std::max<long long>(endMs,
          app.editQuestion.audioStart + 100);
      app.questionDirty = true;
    }
    ImGui::TextDisabled("裁剪：%dms → %dms（至少 100ms）", startMs, endMs);
  }
  ImGui::Separator();
  if (ImGui::Checkbox("启用学习提示（词下划线/词性/释义/发音）", &app.editQuestion.hintsEnabled)) {
    app.questionDirty = true;
  }
  ImGui::TextUnformatted("四个选项（唯一正确答案）");
  for (int i = 0; i < 4; ++i) {
    ImGui::PushID(7000 + i);
    while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
    app.drawTokenField("choice:" + std::to_string(i),
                       app.editQuestion.optionItems[i], app.questionOptions[i],
                       sizeof(app.questionOptions[i]), true);
    ImGui::SameLine();
    if (ImGui::Button("选词##choice_option_pick", ImVec2(64, 0))) {
      app.pickerForChoiceOption = true;
      app.pickerForListenOption = false;
      app.pickerForListenAudio = false;
      app.pickerForTypePrompt = false;
      app.pickerForBlocks = false;
      app.pickerForQuestion = false;
      app.choiceOptionPickIndex = i;
      app.pickerSelected.clear();
      app.pickerOpen = true;
    }
    ImGui::SameLine();
    bool correct = app.questionCorrectIndex == i;
    if (ImGui::RadioButton("正确答案", correct)) {
      app.questionCorrectIndex = i;
      app.questionDirty = true;
    }
    if (correct) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.2f, 0.6f, 0.3f, 1), "✓"); }
    while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
    auto& items = app.editQuestion.optionItems[i];
      app.drawOptionImageEditor(i);
    ImGui::PopID();
  }
  ImGui::Spacing();
  if (ImGui::Button("保存题目##question_save_bottom", ImVec2(120, 34))) app.saveQuestion();
  ImGui::SameLine();
  if (ImGui::Button("取消##question_cancel_bottom", ImVec2(90, 34))) app.screen = App::Screen::Course;
}

std::string ellipsizeLearningText(const std::string& text, float maxWidth) {
  if (maxWidth <= 0) return "";
  if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth) return text;
  const std::string dots = "…";
  std::string result = text;
  while (!result.empty()) {
    std::size_t cut = result.size() - 1;
    while (cut > 0 && (static_cast<unsigned char>(result[cut]) & 0xC0) == 0x80) --cut;
    result.erase(cut);
    if (ImGui::CalcTextSize((result + dots).c_str()).x <= maxWidth) return result + dots;
  }
  return dots;
}

void drawLearningPill(ImDrawList* draw, ImVec2 pos, const std::string& label,
                      const ImVec4& background, const ImVec4& border,
                      const ImVec4& foreground) {
  const float height = 22.0f;
  const ImVec2 size(ImGui::CalcTextSize(label.c_str()).x + 18.0f, height);
  draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + height),
                      ImGui::GetColorU32(background), height * 0.5f);
  draw->AddRect(pos, ImVec2(pos.x + size.x, pos.y + height),
                ImGui::GetColorU32(border), height * 0.5f);
  textAt(ImVec2(pos.x + 9.0f, pos.y + 3.0f), ImGui::GetColorU32(foreground), label, 12.0f);
}

void renderLearningCourseList(App& app) {
  app.loadCourseProgress();
  int chapterCount = static_cast<int>(app.structure.chapters.size());
  int unitCount = 0;
  int courseCount = 0;
  for (auto& chapter : app.structure.chapters) {
    unitCount += static_cast<int>(chapter.units.size());
    for (auto& unit : chapter.units) courseCount += static_cast<int>(unit.courses.size());
  }
  const float avail = ImGui::GetContentRegionAvail().x;
  const float width = std::min(760.0f, std::max(280.0f, avail));
  const float left = ImGui::GetCursorPosX() + std::max(0.0f, (avail - width) * 0.5f);

  const ImVec4 panel = app.dark ? color(24, 33, 48) : color(255, 255, 255);
  const ImVec4 panel2 = app.dark ? color(29, 40, 56) : color(246, 248, 251);
  const ImVec4 panel3 = app.dark ? color(38, 50, 70) : color(233, 237, 244);
  const ImVec4 text = ImGui::GetStyle().Colors[ImGuiCol_Text];
  const ImVec4 muted = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
  const ImVec4 line = app.dark ? color(43, 56, 76) : color(223, 228, 236);
  const ImVec4 accent = ImGui::GetStyle().Colors[ImGuiCol_CheckMark];
  const ImVec4 green = app.dark ? color(76, 199, 127) : color(21, 148, 71);
  const ImVec4 greenSoft = app.dark ? color(23, 52, 35) : color(232, 246, 237);
  const ImVec4 white = color(255, 255, 255);

  auto centered = [&](const std::string& value, float size, const ImVec4& tint) {
    const float textWidth = ImGui::CalcTextSize(value.c_str()).x;
    ImGui::SetCursorPosX(left + std::max(0.0f, (width - textWidth) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, tint);
    if (size > 0.0f) ImGui::PushFont(nullptr, size);
    ImGui::TextUnformatted(value.c_str());
    if (size > 0.0f) ImGui::PopFont();
    ImGui::PopStyleColor();
  };

  const std::string projectName = app.project.name.empty() ? "学习课程" : app.project.name;
  const std::string summary = "共 " + std::to_string(chapterCount) + " 章 · " +
      std::to_string(unitCount) + " 单元 · " + std::to_string(courseCount) +
      " 关 · 完成当前关卡后解锁下一关";
  ImGui::Dummy(ImVec2(0, 8));
  centered("LEARN · 学习模式", 12.0f, accent);
  centered(ellipsizeLearningText(projectName, width - 32.0f), 27.0f, text);
  centered(summary, 13.0f, muted);
  ImGui::Dummy(ImVec2(0, 10));

  if (app.structure.chapters.empty()) {
    centered("还没有课程，请先在项目结构中添加章节、单元和课程。", 0.0f, muted);
    return;
  }

  for (auto& chapter : app.structure.chapters) {
    ImGui::SetCursorPosX(left);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    ImGui::PushFont(nullptr, 20.0f);
    ImGui::TextUnformatted(ellipsizeLearningText(chapter.name, width - 160.0f).c_str());
    ImGui::PopFont();
    ImGui::PopStyleColor();
    ImGui::SetCursorPosX(left);
    int chapterCourses = 0;
    for (auto& unit : chapter.units) chapterCourses += static_cast<int>(unit.courses.size());
    ImGui::TextDisabled("%d 单元 · %d 关", static_cast<int>(chapter.units.size()),
                        chapterCourses);
    ImGui::Dummy(ImVec2(0, 6));

    if (chapter.units.empty()) {
      ImGui::SetCursorPosX(left);
      ImGui::TextDisabled("本章还没有单元");
      ImGui::Dummy(ImVec2(0, 10));
    }
    for (auto& unit : chapter.units) {
      const int rows = static_cast<int>(unit.courses.size());
      const float rowHeight = 80.0f;
      const float cardHeight = 62.0f + std::max(1, rows) * rowHeight + 12.0f;
      ImGui::SetCursorPosX(left);
      const ImVec2 cardPos = ImGui::GetCursorScreenPos();
      ImDrawList* draw = ImGui::GetWindowDrawList();
      draw->AddRectFilled(ImVec2(cardPos.x + 1, cardPos.y + 3),
                          ImVec2(cardPos.x + width - 1, cardPos.y + cardHeight + 3),
                          ImGui::GetColorU32(app.dark ? color(0, 0, 0, 90)
                                                      : color(16, 24, 40, 18)), 16.0f);
      draw->AddRectFilled(cardPos, ImVec2(cardPos.x + width, cardPos.y + cardHeight),
                          ImGui::GetColorU32(panel), 16.0f);
      draw->AddRect(cardPos, ImVec2(cardPos.x + width, cardPos.y + cardHeight),
                    ImGui::GetColorU32(line), 16.0f);
      draw->PushClipRect(cardPos, ImVec2(cardPos.x + width, cardPos.y + cardHeight), true);
      textAt(ImVec2(cardPos.x + 16, cardPos.y + 14),
             ImGui::GetColorU32(text), ellipsizeLearningText(unit.name, width - 130.0f), 16.0f);
      textAt(ImVec2(cardPos.x + 16, cardPos.y + 37),
             ImGui::GetColorU32(muted),
             "共 " + std::to_string(rows) + " 关 · 完成上一关后解锁下一关", 12.5f);
      const std::string unitCount = std::to_string(rows) + " 关";
      const float unitCountWidth = ImGui::CalcTextSize(unitCount.c_str()).x;
      textAt(ImVec2(cardPos.x + width - 16 - unitCountWidth, cardPos.y + 17),
             ImGui::GetColorU32(muted), unitCount, 12.0f);

      for (int i = 0; i < rows; ++i) {
        Course& course = unit.courses[i];
        const float rowTop = cardPos.y + 62.0f + i * rowHeight;
        if (i > 0) {
          draw->AddLine(ImVec2(cardPos.x + 16, rowTop),
                        ImVec2(cardPos.x + width - 16, rowTop),
                        ImGui::GetColorU32(line), 1.0f);
        }
        const bool unlocked = app.unlockedCourseIds.count(course.id) > 0;
        const bool completed = app.completedCourseIds.count(course.id) > 0;
        const bool hasQuestions = !course.questions.empty();
        const App::LearningBest* best = app.bestFor(course.id);
        const float infoWidth = width - 16.0f - 136.0f - 16.0f - 24.0f;
        textAt(ImVec2(cardPos.x + 16, rowTop + 12),
               ImGui::GetColorU32(unlocked ? text : muted),
               ellipsizeLearningText((unlocked ? "" : "🔒 ") + course.name, infoWidth), 15.5f);
        const std::string count = std::to_string(course.questions.size()) + " 道题目 · ";
        const std::string status = completed ? "已完成" : unlocked ? "可学习" : "未解锁";
        float cursorX = cardPos.x + 16;
        textAt(ImVec2(cursorX, rowTop + 34), ImGui::GetColorU32(unlocked ? muted : muted),
               count, 12.0f);
        cursorX += ImGui::CalcTextSize(count.c_str()).x;
        textAt(ImVec2(cursorX, rowTop + 34), ImGui::GetColorU32(
                   completed ? green : unlocked ? accent : muted), status, 12.0f);
        const ImVec4 pillBg = best ? greenSoft : panel2;
        const ImVec4 pillBorder = best ? green : line;
        const ImVec4 pillText = best ? green : muted;
        drawLearningPill(draw, ImVec2(cardPos.x + 16, rowTop + 53),
                         best ? "最佳 " + std::to_string(best->bestAccuracy) + "% · " +
                                    std::to_string(best->bestCorrect) + "/" +
                                    std::to_string(best->bestTotal)
                              : "暂无成绩",
                         pillBg, pillBorder, pillText);
      }
      draw->PopClipRect();

      for (int i = 0; i < rows; ++i) {
        Course& course = unit.courses[i];
        const bool unlocked = app.unlockedCourseIds.count(course.id) > 0;
        const bool completed = app.completedCourseIds.count(course.id) > 0;
        const bool hasQuestions = !course.questions.empty();
        const float rowTop = cardPos.y + 62.0f + i * rowHeight;
        const ImVec2 buttonPos(cardPos.x + width - 16.0f - 136.0f, rowTop + 18.0f);
        ImGui::SetCursorScreenPos(buttonPos);
        ImGui::PushID(course.id.c_str());
        const bool enabled = unlocked && hasQuestions;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f);
        if (enabled) {
          ImGui::PushStyleColor(ImGuiCol_Button, accent);
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                app.dark ? color(129, 169, 255) : color(73, 133, 247));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent);
          ImGui::PushStyleColor(ImGuiCol_Text, white);
        } else {
          ImGui::PushStyleColor(ImGuiCol_Button, panel3);
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, panel3);
          ImGui::PushStyleColor(ImGuiCol_ButtonActive, panel3);
          ImGui::PushStyleColor(ImGuiCol_Text, muted);
        }
        if (!enabled) ImGui::BeginDisabled();
        const std::string buttonLabel = !hasQuestions ? "暂无题目"
            : !unlocked ? "未解锁" : completed ? "再练一次" : "开始这一关";
        if (ImGui::Button(buttonLabel.c_str(), ImVec2(136, 40))) {
          if (completed) {
            app.learningModeCourseId = course.id;
            app.learningModeDialogPending = true;
          } else {
            app.startLearningCourse(&course, false);
          }
        }
        if (!enabled) ImGui::EndDisabled();
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar();
        ImGui::PopID();
      }

      ImGui::SetCursorScreenPos(ImVec2(cardPos.x, cardPos.y + cardHeight));
      ImGui::Dummy(ImVec2(0, 0));
      ImGui::SetCursorPosX(left);
      ImGui::Dummy(ImVec2(0, 8));
    }
  }
}

void renderLearningModeDialog(App& app) {
  if (!ImGui::BeginPopupModal("复习还是自测？##learning_mode", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize)) return;
  Course* course = nullptr;
  for (auto& chapter : app.structure.chapters)
    for (auto& unit : chapter.units)
      for (auto& item : unit.courses)
        if (item.id == app.learningModeCourseId) course = &item;
  if (!course) {
    ImGui::CloseCurrentPopup();
    app.learningModeCourseId.clear();
    ImGui::EndPopup();
    return;
  }
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 460.0f);
  ImGui::TextUnformatted("复习：保留下划线提示、点词释义、答后解析和新知卡片。");
  ImGui::Spacing();
  ImGui::TextUnformatted("自测：不显示提示与解析，跳过新知卡片；"
                         "音频、题图、选项图和作答判定照常。");
  ImGui::Spacing();
  ImGui::TextDisabled("自测成绩不会覆盖复习的历史最佳。");
  ImGui::PopTextWrapPos();
  ImGui::Spacing();
  if (ImGui::Button("复习（正常学习）##learning_review", ImVec2(190, 38))) {
    app.startLearningCourse(course, false);
    ImGui::CloseCurrentPopup();
    app.learningModeCourseId.clear();
  }
  ImGui::SameLine();
  if (ImGui::Button("自测（无提示）##learning_self_test", ImVec2(170, 38))) {
    app.startLearningCourse(course, true);
    ImGui::CloseCurrentPopup();
    app.learningModeCourseId.clear();
  }
  ImGui::SameLine();
  if (ImGui::Button("取消##learning_mode_cancel", ImVec2(90, 38))) {
    ImGui::CloseCurrentPopup();
    app.learningModeCourseId.clear();
  }
  ImGui::EndPopup();
}

void drawRichInline(App& app, const std::vector<RichNode>& nodes, float scale, ImU32 underlineColor = 0);

static float inlineHandwrittenHeight(float scale) {
  // Keep inline drawings close to the surrounding text line; oversized images used
  // to open a large blank band above and below the body copy.
  return std::max(15.0f, ImGui::GetTextLineHeight() * 1.02f) * scale;
}

static void underlineLastItem(ImU32 color) {
  if (!color) return;
  const ImVec2 begin = ImGui::GetItemRectMin();
  const ImVec2 end = ImGui::GetItemRectMax();
  ImGui::GetWindowDrawList()->AddLine(ImVec2(begin.x, end.y + 2),
      ImVec2(end.x, end.y + 2), color, 1.5f);
}

ImFont* richFontFor(App& app, const std::string& code, float size) {
  if (!app.fonts || code.empty()) return nullptr;
  const FontEntry* font = app.fonts->findByCode(code);
  if (!font) return nullptr;
  const fs::path path = app.fonts->fontPath(*font);
  if (path.empty() || !fs::exists(path)) return nullptr;
  const std::string key = utf8(path) + "@" + std::to_string(static_cast<int>(size * 10));
  auto found = app.richFontCache.find(key);
  if (found != app.richFontCache.end()) return found->second;
  ImFont* loaded = ImGui::GetIO().Fonts->AddFontFromFileTTF(
      utf8(path).c_str(), size, nullptr, ImGui::GetIO().Fonts->GetGlyphRangesDefault());
  if (loaded) {
    // Keep project-font glyphs where available and fall back to CJK for missing glyphs.
    ImFontConfig merge;
    merge.MergeMode = true;
    merge.OversampleH = 2;
    merge.OversampleV = 2;
    for (const char* fallback : {"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                                 "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"}) {
      std::error_code ec;
      if (!fs::exists(pathFromUtf8(fallback), ec)) continue;
      ImGui::GetIO().Fonts->AddFontFromFileTTF(fallback, size, &merge,
          ImGui::GetIO().Fonts->GetGlyphRangesChineseFull());
      break;
    }
    app.richFontCache[key] = loaded;
  }
  return loaded;
}

void drawRichNodeInline(App& app, const RichNode& node, float scale,
                        ImU32 underlineColor = 0) {
  const std::string kind = node.kind;
  if (kind == "text") {
    if (!node.text.empty()) {
      ImGui::TextUnformatted(node.text.c_str());
      underlineLastItem(underlineColor);
    }
    return;
  }
  if (kind == "break") { ImGui::NewLine(); return; }
  if (kind == "raw") {
    ImGui::TextUnformatted(node.text.empty() ? node.raw.c_str() : node.text.c_str());
    underlineLastItem(underlineColor);
    return;
  }
  if (kind == "word" || kind == "ref") {
    const VocabEntry* entry = app.vocabulary ? app.vocabByTokenCode(node.code) : nullptr;
    if (!entry) {
      if (node.code == "te") ImGui::TextUnformatted("他/她");
      else ImGui::TextUnformatted(node.raw.c_str());
    } else if (entry->type == "image") {
      SDL_Texture* texture = textureForImage(
          app.renderer, app.currentProjectDirectory() / pathFromUtf8(entry->image),
          app.imageTextures);
      if (!texture) ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔手写文字图片缺失〕");
      else {
        const float h = inlineHandwrittenHeight(scale);
        const float w = std::max(h, h * static_cast<float>(std::max(1, entry->imageWidth)) /
                                        static_cast<float>(std::max(1, entry->imageHeight)));
        ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(w, h));
        underlineLastItem(underlineColor);
      }
    } else {
      ImGui::TextUnformatted(displayName(*entry, app.vocabulary->entries).c_str());
      underlineLastItem(underlineColor);
    }
    return;
  }
  if (kind == "wordaudio" || kind == "audio") {
    const VocabEntry* entry = kind == "wordaudio" && app.vocabulary
        ? app.vocabByTokenCode(node.code) : nullptr;
    std::string relative;
    std::string label = node.code;
    long long start = 0;
    long long duration = 0;
    if (entry) {
      relative = entry->audio;
      if (entry->type == "image") {
        app.ensureImagesLoaded();
        SDL_Texture* texture = nullptr;
        if (!entry->image.empty()) {
          texture = textureForImage(app.renderer,
              app.currentProjectDirectory() / pathFromUtf8(entry->image),
              app.imageTextures);
        }
        if (texture) {
          const float h = inlineHandwrittenHeight(scale);
          const float w = std::max(h, h * static_cast<float>(std::max(1, entry->imageWidth)) /
                                          static_cast<float>(std::max(1, entry->imageHeight)));
          ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(w, h));
          underlineLastItem(underlineColor);
          ImGui::SameLine(0, 2);
        } else {
          ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔手写图缺失〕");
          ImGui::SameLine(0, 2);
        }
        label = entry->codes.empty() ? "发音" : entry->codes.front();
      } else {
        label = displayName(*entry, app.vocabulary->entries);
      }
      start = static_cast<long long>(entry->audioStart);
      duration = static_cast<long long>(entry->audioDuration);
    } else if (kind == "audio") {
      app.ensureAudioLoaded();
      const AudioEntry* found = nullptr;
      if (app.audioStore) {
        for (const auto& audio : app.audioStore->audios)
          if (!audio.code.empty() && (audio.code == node.code)) found = &audio;
      }
      if (!found && !app.courseId.empty()) {
        app.ensureCourseAudioLoaded();
        if (app.courseAudioStore) {
          for (const auto& audio : app.courseAudioStore->audios)
            if (!audio.code.empty() && (audio.code == node.code)) found = &audio;
        }
      }
      if (found) {
        relative = found->file;
        label = found->name.empty() ? found->code : found->name;
        duration = found->duration;
      }
    }
    if (relative.empty()) {
      ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔音频缺失：%s〕", label.c_str());
    } else {
      ImGui::PushID(static_cast<int>(std::hash<std::string>{}(node.raw)));
      if (ImGui::SmallButton(("▶ " + label).c_str())) {
        app.playAudioFile(relative, static_cast<int>(start),
                          static_cast<int>(start + duration));
      }
      ImGui::PopID();
      const bool playing = app.audioPlaying && app.playingAudioFile == relative;
      float fraction = 0.0f;
      if (playing && app.audioPlayDuration > 0.0) {
        fraction = static_cast<float>((ImGui::GetTime() - app.audioPlayStart) /
                                      app.audioPlayDuration);
        fraction = std::max(0.0f, std::min(1.0f, fraction));
      }
      ImGui::SameLine(0, 3);
      ImGui::ProgressBar(fraction, ImVec2(110, 7), "");
      ImGui::SameLine(0, 3);
      if (duration > 0) ImGui::TextDisabled("%.1fs", duration / 1000.0);
    }
    return;
  }
  if (kind == "image") {
    app.ensureImagesLoaded();
    const ImageEntry* found = nullptr;
    if (app.imageStore) {
      for (const auto& image : app.imageStore->images)
        if (!image.code.empty() && (image.code == node.code))
          found = &image;
    }
    if (!found && !app.courseId.empty()) {
      app.ensureCourseImagesLoaded();
      if (app.courseImageStore) {
        for (const auto& image : app.courseImageStore->images)
          if (!image.code.empty() && (image.code == node.code))
            found = &image;
      }
    }
    if (!found) {
      ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失：%s〕", node.code.c_str());
    } else {
      SDL_Texture* texture = textureForImage(
          app.renderer, app.currentProjectDirectory() / pathFromUtf8(found->file),
          app.imageTextures);
      if (!texture) ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失：%s〕", found->code.c_str());
      else {
        const float h = inlineHandwrittenHeight(scale);
        const float w = std::max(h, h * static_cast<float>(std::max(1, found->width)) /
                                        static_cast<float>(std::max(1, found->height)));
        ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(w, h));
      }
    }
    return;
  }
  if (kind == "style") {
    const std::string name = node.name;
    if (name == "color" && !node.color.empty()) {
      unsigned long rgb = std::strtoul(node.color.c_str(), nullptr, 16);
      const ImU32 value = node.color.size() == 8
          ? IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, (rgb >> 24) & 255)
          : IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
      ImGui::PushStyleColor(ImGuiCol_Text, value);
      drawRichInline(app, node.children, scale, underlineColor);
      ImGui::PopStyleColor();
    } else if (name == "size") {
      const float size = std::max(10.0f, ImGui::GetFontSize() *
          std::max(0.2f, std::min(5.0f, node.number)));
      ImGui::PushFont(nullptr, size);
      drawRichInline(app, node.children, scale, underlineColor);
      ImGui::PopFont();
    } else if (name == "title") {
      const int level = std::max(1, std::min(6, static_cast<int>(node.number)));
      const float size = ImGui::GetFontSize() *
          (level == 1 ? 1.6f : level == 2 ? 1.45f : level == 3 ? 1.28f : 1.15f);
      ImGui::PushFont(nullptr, size);
      drawRichInline(app, node.children, scale, underlineColor);
      ImGui::PopFont();
    } else if (name == "strong" || name == "b") {
      const float size = ImGui::GetFontSize();
      if (app.richBoldFont) ImGui::PushFont(app.richBoldFont, size);
      else ImGui::PushFont(nullptr, size * 1.04f);
      drawRichInline(app, node.children, scale, underlineColor);
      ImGui::PopFont();
    } else if (name == "i") {
      const float size = ImGui::GetFontSize();
      if (app.richItalicFont) ImGui::PushFont(app.richItalicFont, size);
      drawRichInline(app, node.children, scale, underlineColor);
      if (app.richItalicFont) ImGui::PopFont();
    } else if (name == "font") {
      const float size = ImGui::GetFontSize();
      ImFont* font = richFontFor(app, node.code, size);
      if (font) ImGui::PushFont(font, size);
      drawRichInline(app, node.children, scale, underlineColor);
      if (font) ImGui::PopFont();
    } else if (name == "underline") {
      unsigned long rgb = std::strtoul(node.color.c_str(), nullptr, 16);
      const ImU32 color = node.color.size() == 8
          ? IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, (rgb >> 24) & 255)
          : IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
      drawRichInline(app, node.children, scale, color);
    } else {
      drawRichInline(app, node.children, scale, underlineColor);
    }
    return;
  }
  if (kind == "block") {
    unsigned long borderValue = std::strtoul(node.color.c_str(), nullptr, 16);
    unsigned long fillValue = std::strtoul(node.secondColor.c_str(), nullptr, 16);
    const ImU32 border = IM_COL32((borderValue >> 16) & 255, (borderValue >> 8) & 255,
                                  borderValue & 255, 255);
    const ImU32 fill = IM_COL32((fillValue >> 16) & 255, (fillValue >> 8) & 255,
                                fillValue & 255, 255);
    const float thickness = std::max(1.0f, node.number);
    auto plainText = [&](auto&& self, const RichNode& current) -> std::string {
      if (current.kind == "text") return current.text;
      std::string value;
      for (const auto& child : current.children) value += self(self, child);
      return value;
    };
    const float textWidth = ImGui::CalcTextSize(
        plainText(plainText, node).c_str()).x + 30.0f;
    const float childWidth = std::min(textWidth, ImGui::GetContentRegionAvail().x);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, fill);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, thickness);
    ImGui::BeginChild(("##rich_block_" + std::to_string(
        static_cast<int>(std::hash<std::string>{}(node.raw)))).c_str(),
        ImVec2(childWidth, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 6);
    if (node.children.empty()) ImGui::TextUnformatted(node.raw.c_str());
    else drawRichInline(app, node.children, scale, underlineColor);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRect(min, max, border, 5.0f, 0, thickness);
    return;
  }
  if (kind == "table") {
    const std::size_t rows = node.table.size();
    std::size_t columns = 1;
    for (const auto& row : node.table) columns = std::max(columns, row.size());
    ImGui::NewLine();
    const int tableId = static_cast<int>(std::hash<std::string>{}(node.raw));
    const float cellWidth = 160.0f;
    const float tableWidth = cellWidth * static_cast<float>(columns);
    const float childHeight = ImGui::GetTextLineHeightWithSpacing() *
        static_cast<float>(rows + 1) + 28.0f;
    if (ImGui::BeginChild(("##rich_table_scroll_" + std::to_string(tableId)).c_str(),
                          ImVec2(0, childHeight), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar |
                              ImGuiWindowFlags_AlwaysHorizontalScrollbar)) {
      if (ImGui::BeginTable(("##rich_table_" + std::to_string(tableId)).c_str(),
              static_cast<int>(columns),
              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                  ImGuiTableFlags_SizingFixedFit,
              ImVec2(tableWidth, 0), 0)) {
        for (int columnIndex = 0; columnIndex < static_cast<int>(columns); ++columnIndex) {
          ImGui::TableSetupColumn(("##cell" + std::to_string(columnIndex)).c_str(),
                                  ImGuiTableColumnFlags_WidthFixed, cellWidth);
        }
        for (const auto& row : node.table) {
          ImGui::TableNextRow();
          for (const auto& cell : row) {
            ImGui::TableNextColumn();
            drawRichInline(app, cell, scale);
          }
        }
        ImGui::EndTable();
      }
    }
    ImGui::EndChild();
    ImGui::NewLine();
    return;
  }
  ImGui::TextUnformatted(node.raw.c_str());
}

void drawRichInline(App& app, const std::vector<RichNode>& nodes, float scale,
                    ImU32 underlineColor) {
  bool lineStart = true;
  for (const auto& node : nodes) {
    if (node.kind == "break") {
      ImGui::NewLine();
      lineStart = true;
      continue;
    }
    if (!lineStart) ImGui::SameLine(0, 0);
    drawRichNodeInline(app, node, scale, underlineColor);
    lineStart = false;
  }
}

void drawRichText(App& app, const std::string& source, float scale) {
  const auto nodes = parseRichText(source);
  bool lineStart = true;
  for (const auto& node : nodes) {
    if (node.kind == "break") {
      ImGui::NewLine();
      lineStart = true;
      continue;
    }
    if (!lineStart) ImGui::SameLine(0, 0);
    drawRichNodeInline(app, node, scale);
    lineStart = false;
  }
  if (!lineStart) ImGui::NewLine();
}

void drawCardSentenceContent(App& app, const Question& question) {
  if (question.segments.empty()) {
    if (!question.sentence.empty()) drawRichText(app, question.sentence);
    return;
  }
  std::string source;
  for (const auto& segment : question.segments) {
    if (segment.kind == "word") {
      std::string code = segment.vocabId;
      if (app.vocabulary) {
        for (const auto& entry : app.vocabulary->entries) {
          if (entry.id != segment.vocabId) continue;
          if (!entry.codes.empty()) code = trimCopy(entry.codes.front());
          break;
        }
      }
      source += "#<" + code + ">";
    } else {
      source += segment.text;
    }
  }
  drawRichText(app, source);
}

void renderLearning(App& app) {
  app.ensureLearningStatsLoaded();
  if (app.learningScrollTop) {
    ImGui::SetScrollY(0.0f);
    app.learningScrollTop = false;
  }
  if (app.learningModeDialogPending) {
    ImGui::OpenPopup("复习还是自测？##learning_mode");
    app.learningModeDialogPending = false;
  }
  renderLearningModeDialog(app);
  if (app.learningCourseId.empty() && app.learningQuestionId.empty()) {
    app.learningComplete = false;
  }
  if (app.structure.chapters.empty() && !app.folder.empty()) {
    app.store->loadProject(app.folder, app.project, app.structure);
  }
  auto back = [&] {
    app.learningHintId.clear();
    app.stopAudioPlayback();
    if (!app.learningQuestionId.empty()) app.learningExitConfirm = true;
    else {
      app.learningCourseId.clear();
      app.learningQuestionId.clear();
      app.learningShowList = false;
      app.learningComplete = false;
      app.screen = App::Screen::Structure;
    }
  };
  if (ImGui::Button("←", ImVec2(50, 30))) back();
  ImGui::SameLine();
  ImGui::TextDisabled("学习模式（只读）");
  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) back();
  if (app.learningExitConfirm) {
    ImGui::OpenPopup("##learning_exit_confirm");
    app.learningExitConfirm = false;
  }
  if (ImGui::BeginPopupModal("##learning_exit_confirm", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextWrapped("退出将丢失当前课程的题目进度，确定退出？");
    if (ImGui::Button("继续留下", ImVec2(120, 32))) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (ImGui::Button("退出", ImVec2(120, 32))) {
      app.stopAudioPlayback();
      app.learningQuestionId.clear();
      app.learningCourseId.clear();
      app.learningShowList = true;
      app.learningComplete = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::Spacing();
  Course* course = nullptr;
  if (!app.learningCourseId.empty()) {
    for (auto& chapter : app.structure.chapters) {
      for (auto& unit : chapter.units) {
        for (auto& item : unit.courses) {
          if (item.id == app.learningCourseId) course = &item;
        }
      }
    }
  }
  if (app.learningQuestionId.empty() && !app.learningComplete) {
    if (app.learningShowList) {
      renderLearningCourseList(app);
      return;
    }
    app.loadCourseProgress();
    Course* current = app.currentCourse();
    if (current == nullptr) {
      if (!app.allCoursesCompleted()) {
        app.learningShowList = true;
        return;
      }
      app.learningComplete = true;
      app.learningCourseId.clear();
    } else {
      app.learningSelfTest = false;
      app.courseId = current->id;
      app.beginLearningRun(current);
      app.learningCourseId = current->id;
      course = current;
      app.learningQuestionId = current->questions.empty() ? "" : current->questions.front().id;
      app.learningComplete = false;
    }
  }
  if (app.learningComplete) {
    const bool selfTest = app.learningSelfTest;
    pageTitle("LEARN", selfTest ? "自测完成" : "本课完成", course ? course->name : "");
    ImGui::TextWrapped(selfTest ? "本次自测完成；不覆盖复习历史最佳。"
                                : "你已完成本课全部题目。");
    if (app.learningRunEligible > 0) {
      const int runAccuracy = static_cast<int>(std::lround(
          app.learningRunCorrect * 100.0 / app.learningRunEligible));
      ImGui::Text("首次答对 %d / %d · 正确率 %d%%", app.learningRunCorrect,
                  app.learningRunEligible, runAccuracy);
      const App::LearningBest* best = app.bestFor(app.learningCourseId);
      if (best) {
        ImGui::TextDisabled(selfTest ? "复习历史最佳 %d%% · %d/%d（未覆盖）"
                                     : "历史最佳 %d%% · %d/%d", best->bestAccuracy,
                            best->bestCorrect, best->bestTotal);
      }
      if (!selfTest && app.learningRunBestRefreshed) {
        ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.28f, 1), "刷新最佳");
      }
    } else {
      ImGui::TextDisabled("本课没有可作答题目，不计入正确率。");
    }
    auto courses = app.allCoursesFlat();
    for (std::size_t i = 0; !selfTest && i + 1 < courses.size(); ++i) {
      if (courses[i]->id != app.learningCourseId) continue;
      Course* next = courses[i + 1];
      if (app.unlockedCourseIds.count(next->id) && !next->questions.empty()) {
        if (ImGui::Button(("下一课：" + next->name + "##learning_next_course").c_str(),
                          ImVec2(-1, 42))) {
          app.learningComplete = false;
          app.learningSelfTest = false;
          app.courseId = next->id;
          app.beginLearningRun(next);
          app.learningCourseId = next->id;
          app.learningQuestionId = next->questions.front().id;
          app.learningAnswered = false;
          app.learningSelected = -1;
        }
      }
      break;
    }
    if (ImGui::Button("课程列表##learning_done_list", ImVec2(-1, 38))) {
      app.learningComplete = false;
      app.learningQuestionId.clear();
      app.learningCourseId.clear();
      app.learningShowList = true;
    }
    if (ImGui::Button("返回##learning_done_back", ImVec2(-1, 38))) {
      app.learningComplete = false;
      app.learningQuestionId.clear();
      app.learningCourseId.clear();
      app.screen = App::Screen::Structure;
    }
    return;
  }
  if (app.learningQuestionId.empty()) {
    if (!course) {
      int courseCount = 0;
      for (auto& chapter : app.structure.chapters)
        for (auto& unit : chapter.units) courseCount += unit.courses.size();
      if (courseCount == 1) {
        for (auto& chapter : app.structure.chapters)
          for (auto& unit : chapter.units)
            for (auto& item : unit.courses)
              if (course == nullptr) { app.learningCourseId = item.id; course = &item; }
        if (course && !course->questions.empty()) {
          app.learningSelfTest = false;
          app.courseId = course->id;
          app.beginLearningRun(course);
          app.learningQuestionId = course->questions.front().id;
          app.learningComplete = false;
        }
      } else {
        renderLearningCourseList(app);
        return;
      }
    }
    if (course && !course->questions.empty()) {
      if (app.learningRunCourseId != course->id) {
        app.learningSelfTest = false;
        app.beginLearningRun(course);
      }
      app.learningQuestionId = course->questions.front().id;
      app.learningComplete = false;
    }
    if (app.learningQuestionId.empty()) return;
  }
  if (!course) return;
  Question* question = nullptr;
  for (auto& item : course->questions) {
    if (item.id == app.learningQuestionId) question = &item;
  }
  if (!question) return;
  if (app.learningSelfTest && !app.answerableQuestion(*question)) {
    Question* next = app.nextAnswerableQuestion(course, question);
    if (next) {
      app.learningQuestionId = next->id;
      app.learningAnswered = false;
      app.learningWrongExplain = false;
      app.learningHintId.clear();
      app.learningQuestionRenderedId.clear();
      app.explainQuestionId.clear();
      return;
    }
    app.finishLearning();
    return;
  }
  if (app.learningRunQuestionId != question->id) {
    app.learningRunQuestionId = question->id;
    app.learningRunQuestionCounted = false;
    app.learningWrongExplain = false;
  }
  if (!app.learningRunQuestionCounted && app.answerableQuestion(*question)) {
    if (app.learningAnswered) app.recordLearningAttempt(true);
    else if (app.learningWrongExplain) app.recordLearningAttempt(false);
  }
  if (app.learningRunEligible > 0) {
    if (app.learningSelfTest) {
      ImGui::TextDisabled("自测 · 第 %d / %d 题 · 首次答对 %d · 已答 %d",
                          app.answerableQuestionPosition(course, question),
                          app.learningRunEligible, app.learningRunCorrect,
                          app.learningRunAnswered);
    } else {
      ImGui::TextDisabled("首次答对 %d · 已答 %d", app.learningRunCorrect,
                          app.learningRunAnswered);
    }
  }
  if (app.learningQuestionRenderedId != question->id) {
    app.learningQuestionRenderedId = question->id;
    app.questionAudioAutoId.clear();
    app.stopAudioPlayback();
  }
  if (app.explainQuestionId != question->id) {
    app.explainQuestionId = question->id;
    app.learningWrongExplain = false;
  }
  if (!app.learningSelfTest &&
      (app.learningAnswered || app.learningWrongExplain) && !question->explain.empty()) {
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 430,
                                   ImGui::GetIO().DisplaySize.y - 330), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(420, 150), ImGuiCond_Always);
    ImGui::Begin("解析##explain_panel", nullptr, ImGuiWindowFlags_NoCollapse);
    ImGui::TextWrapped("%s", question->explain.c_str());
    ImGui::End();
  }
  if (question->type == "custom") {
    app.ensureVocabularyLoaded();
    const std::string mode = question->customMode.empty() ? "choice" : question->customMode;
    if (app.arrangeQuestionId != question->id) {
      app.arrangeQuestionId = question->id;
      app.arrangePool = question->blocks;
      std::random_device rd;
      std::mt19937 gen(rd());
      std::shuffle(app.arrangePool.begin(), app.arrangePool.end(), gen);
      app.arrangeSelected.clear();
      app.learningAnswered = false;
    }
    const std::string kind = question->customLabel.empty() ? "自定义题型" : question->customLabel;
    pageTitle("LEARN", kind, "自定义题型 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    if (!question->customBody.empty()) {
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.96f, 0.97f, 0.99f, 1));
      ImGui::BeginChild("##custom_body", ImVec2(-1, 120), true);
      std::istringstream bodyLines(question->customBody);
      std::string bodyLine;
      int tokenCounter = 0;
      while (std::getline(bodyLines, bodyLine)) {
        std::size_t pos = 0;
        while (pos <= bodyLine.size()) {
          const std::size_t space = bodyLine.find(' ', pos);
          const std::string raw = space == std::string::npos
              ? bodyLine.substr(pos) : bodyLine.substr(pos, space - pos);
          const VocabEntry* match =
              (!app.learningSelfTest && question->hintsEnabled) ? app.matchPassageToken(raw) : nullptr;
          if (match) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.43f, 0.92f, 0.10f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.43f, 0.92f, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.18f, 0.43f, 0.92f, 1.0f));
            const std::string id = raw + "##ctoken" + std::to_string(tokenCounter++);
            if (ImGui::Button(id.c_str(), ImVec2(0, 0))) {
              app.learningHintId = match->id;
              app.learningHintPos = ImGui::GetItemRectMax();
              app.learningHintJustOpened = true;
            }
            ImGui::PopStyleColor(4);
          } else {
            ImGui::TextUnformatted(raw.c_str());
          }
          if (space == std::string::npos) break;
          ImGui::SameLine(0, 4);
          pos = space + 1;
        }
        ImGui::NewLine();
      }
      ImGui::EndChild();
      ImGui::PopStyleColor();
    }
    bool promptStructured = false;
    for (const auto& item : question->promptItems) if (item.kind == "vocab") promptStructured = true;
    if (promptStructured) {
      for (const auto& item : question->promptItems) {
        if (item.kind == "vocab" && app.vocabulary) {
          const VocabEntry* entry = nullptr;
          for (const auto& candidate : app.vocabulary->entries) {
            if (candidate.id == item.vocabId) { entry = &candidate; break; }
          }
          if (entry && entry->type == "image") {
            SDL_Texture* texture = textureForImage(app.renderer,
                app.currentProjectDirectory() / pathFromUtf8(entry->image), app.imageTextures);
            if (texture) ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(26, 26));
          } else if (entry) {
            ImGui::TextUnformatted(displayName(*entry, app.vocabulary->entries).c_str());
          }
        } else if (!item.text.empty()) {
          ImGui::TextUnformatted(item.text.c_str());
        }
        ImGui::SameLine();
      }
      ImGui::NewLine();
    } else if (!question->prompt.empty()) {
      ImGui::TextWrapped("%s", question->prompt.c_str());
    }
    if (mode == "choice") {
      app.drawChoiceOptions(*question);
      app.drawChoiceConfirm(course, question);
      if (!app.learningSelfTest && question->hintsEnabled) app.drawVocabHint();
      return;
    }
    if (mode == "type") {
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##custom_input", "输入答案后确认", app.typeLearnInput,
                               sizeof(app.typeLearnInput));
      const bool lastCustom = course->questions.empty() ||
                              course->questions.back().id == question->id;
      if (app.learningAnswered) {
        ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.28f, 1), "回答正确");
        if (ImGui::Button((std::string(lastCustom ? "完成" : "下一题") + "##custom_next").c_str(),
                          ImVec2(-1, 40))) {
          if (lastCustom) {
            app.finishLearning();
          } else {
            for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
              if (course->questions[i].id == question->id) {
                app.learningQuestionId = course->questions[i + 1].id;
                break;
              }
            }
            app.learningAnswered = false;
            app.typeLearnInput[0] = 0;
          }
        }
      } else if (app.typeLearnInput[0]) {
        if (ImGui::Button("确认答案##custom_confirm", ImVec2(-1, 40))) {
          auto normalizeCustom = [&](std::string value) {
            std::string out;
            for (char c : value) {
              if (question->ignoreSpace &&
                  (std::isspace(static_cast<unsigned char>(c)) ||
                   std::ispunct(static_cast<unsigned char>(c)))) {
                continue;
              }
              out += static_cast<char>(question->ignoreCase
                  ? std::tolower(static_cast<unsigned char>(c)) : c);
            }
            return out;
          };
          const std::string typed = normalizeCustom(app.typeLearnInput);
          bool ok = false;
          for (const auto& answer : question->acceptedAnswers) {
            if (typed == normalizeCustom(answer)) {
              ok = true;
              break;
            }
          }
          if (ok) {
            app.learningAnswered = true;
            app.showToast("回答正确");
          } else {
            app.learningWrongExplain = true; app.showToast("回答错误，请再试一次");
          }
        }
      }
      if (!app.learningSelfTest && question->hintsEnabled) app.drawVocabHint();
      return;
    }
    if (mode == "blocks") {
      ImGui::TextUnformatted("已选");
      for (std::size_t i = 0; i < app.arrangeSelected.size(); ++i) {
        ImGui::PushID(static_cast<int>(i) + 24000);
        if (app.drawBlockChip(app.arrangeSelected[i], "##custom_chip_selected",
                              app.learningAnswered, false)) {
          if (!app.learningAnswered) {
            app.arrangePool.push_back(app.arrangeSelected[i]);
            app.arrangeSelected.erase(app.arrangeSelected.begin() + i);
            ImGui::PopID();
            break;
          }
        }
        ImGui::SameLine();
        ImGui::PopID();
      }
      ImGui::NewLine();
      ImGui::TextUnformatted("词块池");
      for (std::size_t i = 0; i < app.arrangePool.size(); ++i) {
        ImGui::PushID(static_cast<int>(i) + 25000);
        if (app.drawBlockChip(app.arrangePool[i], "##custom_chip_pool", false, true)) {
          if (!app.learningAnswered) {
            app.arrangeSelected.push_back(app.arrangePool[i]);
            app.arrangePool.erase(app.arrangePool.begin() + i);
            ImGui::PopID();
            break;
          }
        }
        ImGui::PopID();
      }
      const bool lastCustom = course->questions.empty() ||
                              course->questions.back().id == question->id;
      if (app.learningAnswered) {
        ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.28f, 1), "回答正确");
        if (ImGui::Button((std::string(lastCustom ? "完成" : "下一题") + "##custom_blocks_next").c_str(),
                          ImVec2(-1, 40))) {
          if (lastCustom) {
            app.finishLearning();
          } else {
            for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
              if (course->questions[i].id == question->id) {
                app.learningQuestionId = course->questions[i + 1].id;
                break;
              }
            }
            app.learningAnswered = false;
            app.arrangeSelected.clear();
          }
        }
      } else if (!app.arrangeSelected.empty()) {
        if (ImGui::Button("确认答案##custom_blocks_confirm", ImVec2(-1, 40))) {
          std::vector<std::string> got;
          for (const auto& block : app.arrangeSelected) got.push_back(block.id);
          bool ok = false;
          if (!question->answers.empty()) {
            for (const auto& ids : question->answers) if (ids == got) ok = true;
          } else {
            std::vector<std::string> right;
            for (const auto& block : question->blocks) if (block.ok) right.push_back(block.id);
            ok = right == got;
          }
          if (ok) {
            app.learningAnswered = true;
            app.showToast("回答正确");
          } else {
            app.learningWrongExplain = true; app.showToast("回答错误，请重新选择");
          }
        }
      }
      return;
    }
    if (mode == "none") {
      ImGui::TextDisabled("这一页没有需要作答的内容。");
      const bool lastCustom = course->questions.empty() ||
                              course->questions.back().id == question->id;
      if (ImGui::Button((std::string(lastCustom ? "完成" : "继续") + "##custom_none_next").c_str(),
                        ImVec2(-1, 40))) {
        if (lastCustom) {
          app.finishLearning();
        } else {
          for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
            if (course->questions[i].id == question->id) {
              app.learningQuestionId = course->questions[i + 1].id;
              break;
            }
          }
        }
      }
      return;
    }
    return;
  }
  if (question->type == "cloze") {
    if (app.clozeQuestionId != question->id) {
      app.clozeQuestionId = question->id;
      app.clozeFilled.assign(8, -1);
      app.learningAnswered = false;
    }
    pageTitle("LEARN", question->name, "选词填空 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    app.ensureVocabularyLoaded();
    bool promptStructured = false;
    for (const auto& item : question->promptItems) {
      if (item.kind == "vocab") promptStructured = true;
    }
    if (promptStructured) {
      for (const auto& item : question->promptItems) {
        if (item.kind == "vocab" && app.vocabulary) {
          const VocabEntry* entry = nullptr;
          for (const auto& candidate : app.vocabulary->entries) {
            if (candidate.id == item.vocabId) { entry = &candidate; break; }
          }
          if (entry && entry->type == "image") {
            SDL_Texture* texture = textureForImage(app.renderer,
                app.currentProjectDirectory() / pathFromUtf8(entry->image), app.imageTextures);
            if (texture) {
              ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(28, 28));
            } else {
              ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1), "〔图片缺失〕");
            }
          } else if (entry) {
            ImGui::TextUnformatted(displayName(*entry, app.vocabulary->entries).c_str());
          }
        } else if (!item.text.empty()) {
          ImGui::TextUnformatted(item.text.c_str());
        }
        ImGui::SameLine();
      }
      ImGui::NewLine();
    } else if (!question->prompt.empty()) {
      ImGui::TextWrapped("%s", question->prompt.c_str());
    }
    const std::vector<std::string> parts = clozeSplit(question->clozeText);
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (!parts[i].empty()) ImGui::TextWrapped("%s", parts[i].c_str());
      if (i + 1 < parts.size()) {
        ImGui::PushID(static_cast<int>(i) + 19000);
        const bool filled = static_cast<int>(i) < static_cast<int>(app.clozeFilled.size()) && app.clozeFilled[i] >= 0;
        std::string label = filled ? question->options[app.clozeFilled[i]] : "＿＿";
        if (filled && app.vocabulary) {
          for (const auto& entry : app.vocabulary->entries) {
            if (entry.type != "image" || entry.codes.empty() || entry.codes.front() != label) continue;
            SDL_Texture* texture = textureForImage(app.renderer,
                app.currentProjectDirectory() / pathFromUtf8(entry.image), app.imageTextures);
            if (texture) {
              ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(24, 24));
              ImGui::SameLine();
            }
            break;
          }
        }
        if (ImGui::Button((label + "##blank").c_str(), ImVec2(90, 34)) && !app.learningAnswered) {
          app.clozeFilled[i] = -1;
        }
        ImGui::PopID();
        ImGui::SameLine();
      }
    }
    ImGui::NewLine();
    ImGui::TextDisabled("候选词");
    for (std::size_t i = 0; i < question->options.size(); ++i) {
      if (question->options[i].empty()) continue;
      bool used = false;
      for (int value : app.clozeFilled) if (value == static_cast<int>(i)) used = true;
      bool hasVocab = false;
      if (i < question->clozeItems.size()) {
        for (const auto& item : question->clozeItems[i]) {
          if (item.kind == "vocab") hasVocab = true;
        }
      }
      auto fill = [&] {
        for (std::size_t slot = 0; slot < app.clozeFilled.size(); ++slot) {
          if (app.clozeFilled[slot] < 0) { app.clozeFilled[slot] = static_cast<int>(i); break; }
        }
      };
      if (hasVocab) {
        ImGui::PushID(static_cast<int>(i) + 21000);
        if (used) ImGui::BeginDisabled();
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##cloze_cand", ImVec2(220, 40));
        const bool clicked = ImGui::IsItemClicked() && !app.learningAnswered && !used;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(pos, ImVec2(pos.x + 220, pos.y + 40),
                            ImGui::GetColorU32(ImGuiCol_Button), 6);
        float x = pos.x + 8;
        for (const auto& item : question->clozeItems[i]) {
          if (item.kind == "vocab" && app.vocabulary) {
            const VocabEntry* entry = nullptr;
            for (const auto& candidate : app.vocabulary->entries) {
              if (candidate.id == item.vocabId) { entry = &candidate; break; }
            }
            if (entry && entry->type == "image") {
              SDL_Texture* texture = textureForImage(app.renderer,
                  app.currentProjectDirectory() / pathFromUtf8(entry->image),
                  app.imageTextures);
              if (texture) {
                draw->AddImage(reinterpret_cast<ImTextureID>(texture), ImVec2(x, pos.y + 8),
                               ImVec2(x + 24, pos.y + 32));
                x += 30;
              }
            } else if (entry) {
              const std::string text = displayName(*entry, app.vocabulary->entries);
              draw->AddText(ImVec2(x, pos.y + 12), ImGui::GetColorU32(ImGuiCol_Text),
                            text.c_str());
              x += ImGui::CalcTextSize(text.c_str()).x + 6;
            }
          } else if (!item.text.empty()) {
            draw->AddText(ImVec2(x, pos.y + 12), ImGui::GetColorU32(ImGuiCol_Text),
                          item.text.c_str());
            x += ImGui::CalcTextSize(item.text.c_str()).x + 6;
          }
        }
        if (clicked) fill();
        if (used) ImGui::EndDisabled();
        ImGui::PopID();
        ImGui::SameLine();
      } else {
        if (used) ImGui::BeginDisabled();
        if (ImGui::Button(question->options[i].c_str(), ImVec2(90, 34)) &&
            !app.learningAnswered) {
          fill();
        }
        if (used) ImGui::EndDisabled();
        ImGui::SameLine();
      }
    }
    ImGui::NewLine();
    bool full = true;
    for (std::size_t i = 0; i < question->clozeOrder.size(); ++i)
      if (static_cast<int>(i) >= static_cast<int>(app.clozeFilled.size()) || app.clozeFilled[i] < 0) full = false;
    if (app.learningAnswered) {
      ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.28f, 1), "回答正确");
      const bool lastCloze = course->questions.empty() ||
                             course->questions.back().id == question->id;
      const std::string clozeLabel =
          lastCloze ? "完成##cloze_next" : "下一题##cloze_next";
      if (ImGui::Button(clozeLabel.c_str(), ImVec2(-1, 40))) {
        if (lastCloze) {
          app.finishLearning();
        } else {
          for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
            if (course->questions[i].id == question->id) {
              app.learningQuestionId = course->questions[i + 1].id;
              app.learningAnswered = false;
              break;
            }
          }
        }
      }
    } else if (full) {
      if (ImGui::Button("确认答案##cloze_confirm", ImVec2(-1, 40))) {
        bool ok = true;
        for (std::size_t i = 0; i < question->clozeOrder.size(); ++i)
          if (app.clozeFilled[i] != question->clozeOrder[i]) ok = false;
        if (ok) app.learningAnswered = true;
        else app.learningWrongExplain = true; app.showToast("回答错误，请重新选择");
      }
    }
    return;
  }
  if (question->type == "reading") {
    app.ensureVocabularyLoaded();
    if (app.readingQuestionId != question->id) {
      app.readingQuestionId = question->id;
      app.learningAnswered = false;
      app.typeLearnInput[0] = 0;
    }
    pageTitle("LEARN", question->name, "阅读短文 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    if (!question->passage.empty()) {
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.96f, 0.97f, 0.99f, 1));
      ImGui::BeginChild("##reading_passage", ImVec2(-1, 140), true);
      std::istringstream lines(question->passage);
      std::string line;
      int tokenCounter = 0;
      while (std::getline(lines, line)) {
        std::size_t pos = 0;
        while (pos <= line.size()) {
          const std::size_t space = line.find(' ', pos);
          const std::string raw = space == std::string::npos
              ? line.substr(pos) : line.substr(pos, space - pos);
          const VocabEntry* match =
              (!app.learningSelfTest && question->hintsEnabled) ? app.matchPassageToken(raw) : nullptr;
          if (match) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.43f, 0.92f, 0.10f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.43f, 0.92f, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.18f, 0.43f, 0.92f, 1.0f));
            const std::string id = raw + "##rtoken" + std::to_string(tokenCounter++);
            if (ImGui::Button(id.c_str(), ImVec2(0, 0))) {
              app.learningHintId = match->id;
              app.learningHintPos = ImGui::GetItemRectMax();
              app.learningHintJustOpened = true;
              if (!match->audio.empty()) {
                app.playAudioFile(match->audio, static_cast<int>(match->audioStart),
                                  static_cast<int>(match->audioEnd));
              }
            }
            ImGui::PopStyleColor(4);
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, max.y - 2),
                                                ImVec2(max.x, max.y - 2),
                                                IM_COL32(47, 111, 235, 255), 1.5f);
          } else {
            ImGui::TextUnformatted(raw.c_str());
          }
          if (space == std::string::npos) break;
          ImGui::SameLine(0, 4);
          pos = space + 1;
        }
        ImGui::NewLine();
      }
      ImGui::EndChild();
      ImGui::PopStyleColor();
    }
    if (!question->prompt.empty()) ImGui::TextWrapped("%s", question->prompt.c_str());
    if (question->answerMode == "type") {
      ImGui::SetNextItemWidth(-1);
      if (ImGui::InputTextWithHint("##reading_input", "输入答案后确认",
                                   app.typeLearnInput, sizeof(app.typeLearnInput))) {
        if (!app.learningAnswered) app.learningAnswered = false;
      }
      const bool lastReading = course->questions.empty() ||
                               course->questions.back().id == question->id;
      if (app.learningAnswered) {
        ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.28f, 1), "回答正确");
      }
      if (app.typeLearnInput[0]) {
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 58);
        const std::string label = app.learningAnswered
            ? (lastReading ? "完成" : "下一题") : "确认答案";
        if (ImGui::Button((label + "##reading_confirm").c_str(), ImVec2(-1, 42))) {
          if (app.learningAnswered) {
            if (lastReading) {
              app.finishLearning();
            } else {
              for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
                if (course->questions[i].id == question->id) {
                  app.learningQuestionId = course->questions[i + 1].id;
                  break;
                }
              }
            }
            app.learningAnswered = false;
            app.typeLearnInput[0] = 0;
          } else {
            auto normalizeReading = [&](std::string value) {
              std::string out;
              for (char c : value) {
                if (question->ignoreSpace &&
                    (std::isspace(static_cast<unsigned char>(c)) ||
                     std::ispunct(static_cast<unsigned char>(c)))) {
                  continue;
                }
                out += static_cast<char>(question->ignoreCase
                    ? std::tolower(static_cast<unsigned char>(c)) : c);
              }
              return out;
            };
            const std::string typed = normalizeReading(app.typeLearnInput);
            bool ok = false;
            for (const auto& answer : question->acceptedAnswers) {
              if (typed == normalizeReading(answer)) { ok = true; break; }
            }
            if (ok) {
              app.learningAnswered = true;
              app.showToast(lastReading ? "回答正确，本课完成" : "回答正确");
            } else {
              app.learningWrongExplain = true; app.showToast("回答错误，请再试一次");
            }
          }
        }
      }
    } else {
      app.drawChoiceOptions(*question);
      app.drawChoiceConfirm(course, question);
    }
    if (!app.learningSelfTest && question->hintsEnabled) app.drawVocabHint();
    return;
  }
  if (question->type == "card") {
    app.ensureVocabularyLoaded();
    pageTitle("LEARN", "新知卡片", "新知卡片 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    bool hasImage = false;
    if (!question->card.wordVocabId.empty() && app.vocabulary) {
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.id != question->card.wordVocabId || entry.type != "image") continue;
        SDL_Texture* texture = textureForImage(app.renderer,
            app.currentProjectDirectory() / pathFromUtf8(entry.image), app.imageTextures);
        if (texture) {
          float h = 48.0f;
          float w = h * static_cast<float>(std::max(1, entry.imageWidth)) /
                    static_cast<float>(std::max(1, entry.imageHeight));
          ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(w, h));
          hasImage = true;
        }
      }
    }
    if (!hasImage) {
      ImGui::PushFont(nullptr, 28.0f);
      ImGui::TextUnformatted(question->card.word.c_str());
      ImGui::PopFont();
    }
    if (!question->card.pron.empty()) ImGui::TextDisabled("/%s/", question->card.pron.c_str());
    drawRichText(app, question->card.def);
    if (!question->card.detail.empty()) drawRichText(app, question->card.detail);
    if (!question->segments.empty() || !question->sentence.empty()) {
      ImGui::TextDisabled("例句");
      drawCardSentenceContent(app, *question);
    }
    for (const auto& ex : question->card.examples) {
      drawRichText(app, ex.l);
      if (!ex.z.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.48f, 0.55f, 1));
        drawRichText(app, ex.z);
        ImGui::PopStyleColor();
      }
    }
    ImGui::TextDisabled("这是介绍卡，不计分；点「继续」进入下一题。");
    bool lastCard = !course->questions.empty() && course->questions.back().id == question->id;
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 58);
    if (ImGui::Button(lastCard ? "完成##card_done" : "继续##card_next", ImVec2(-1, 42))) {
      if (lastCard) { app.finishLearning(); }
      else {
        for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
          if (course->questions[i].id == question->id) {
            app.learningQuestionId = course->questions[i + 1].id;
            break;
          }
        }
      }
    }
    return;
  }
  if (question->type == "dialog") {
    app.ensureVocabularyLoaded();
    pageTitle("LEARN", question->prompt.empty() ? question->name : question->prompt,
              "选择对话 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    for (std::size_t i = 0; i < question->lines.size(); ++i) {
      const auto& line = question->lines[i];
      if (line.who.empty() && line.text.empty()) continue;
      const float indent = (i % 2 == 0) ? 0.0f : 64.0f;
      ImGui::Indent(indent);
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.48f, 0.55f, 1));
      ImGui::TextUnformatted(line.who.empty() ? std::to_string(i + 1).c_str() : line.who.c_str());
      ImGui::PopStyleColor();
      ImGui::TextWrapped("%s", line.text.empty() ? "……" : line.text.c_str());
      ImGui::Unindent(indent);
      ImGui::Separator();
    }
    ImGui::Spacing();
    app.drawChoiceOptions(*question);
    app.drawChoiceConfirm(course, question);
    return;
  }
  if (question->type == "listen") {
    if (app.listenAutoId != question->id) {
      app.listenAutoId = question->id;
      app.listenSel = -1;
      app.learningAnswered = false;
      // Audio wins; a valid file plays exactly as before. When it is absent or
      // missing on disk the same button/auto-play path synthesizes the TTS text.
      app.playListenAudio(*question);
    }
    pageTitle("LEARN", question->prompt.empty() ? question->name : question->prompt,
              "听音选择 · " + course->name);
    app.drawQuestionImage(*question);
    const bool listenFileExists = !question->audio.empty() &&
        fs::exists(app.currentProjectDirectory() / pathFromUtf8(question->audio));
    const std::string ttsText = trimCopy(question->tts).empty()
                                    ? trimCopy(question->prompt) : trimCopy(question->tts);
    const bool listenPlayable = listenFileExists || !ttsText.empty();
    const std::string ttsLang = resolveTtsLang(question->ttsLang, app.projectTtsLang());
    const std::string expectedKey = listenFileExists
        ? question->audio
        : "tts://" + app.ttsCachePath(ttsText, ttsLang).filename().string();
    const bool listenIsPlaying = app.audioPlaying && app.playingAudioFile == expectedKey;
    if (!listenFileExists) {
      const bool ttsEngineReady = detectTtsEngine().available;
      if (!ttsText.empty()) {
        ImGui::TextColored(ImVec4(0.8f, 0.35f, 0.05f, 1),
                           "本题缺少音频，将使用 TTS 朗读：%s · %s", ttsText.c_str(),
                           ttsLang.c_str());
        if (!ttsEngineReady) {
          ImGui::TextColored(ImVec4(0.8f, 0.25f, 0.2f, 1), "系统 TTS 不可用：%s",
                             detectTtsEngine().error.c_str());
        }
      } else {
        ImGui::TextColored(ImVec4(0.8f, 0.25f, 0.2f, 1),
                           "本题缺少音频，且没有可朗读的文本（TTS）");
      }
    }
    std::string playLabel = listenIsPlaying ? "播放中…##listen_play"
        : (app.listenAutoId == question->id ? "重新播放##listen_play" : "播放音频##listen_play");
    if (!listenPlayable) ImGui::BeginDisabled();
    if (ImGui::Button(playLabel.c_str(), ImVec2(140, 32)) && listenPlayable) {
      if (listenFileExists) {
        std::fprintf(stderr, "FORGE_LEARN listenPlay %s %lld..%lld\n", question->audio.c_str(),
                     static_cast<long long>(question->audioStart),
                     static_cast<long long>(question->audioEnd));
      }
      app.playListenAudio(*question);
    }
    if (!listenPlayable) ImGui::EndDisabled();

    for (int i = 0; i < static_cast<int>(std::max(question->options.size(), question->optionItems.size())); ++i) {
      bool selected = app.listenSel == i;
      bool correct = app.learningAnswered && i == question->correctIndex;
      bool structured = i < static_cast<int>(question->optionItems.size()) &&
                        !question->optionItems[i].empty();
      ImGui::PushID(i);
      if (structured) {
        if (app.drawStructuredOptionRow(question->optionItems[i], i, selected, correct) &&
            !app.learningAnswered && listenPlayable) {
          app.listenSel = i;
        }
      } else {
        if (correct) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.94f, 0.82f, 1));
        else if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.85f, 0.91f, 1, 1));
        const std::string fallback = i < static_cast<int>(question->options.size())
            ? question->options[i] : "";
        if (ImGui::Button(fallback.c_str(), ImVec2(-1, 42)) && !app.learningAnswered && listenPlayable) {
          app.listenSel = i;
        }
        if (correct || selected) ImGui::PopStyleColor();
      }
      ImGui::PopID();
    }
    if (!app.learningAnswered && app.listenSel >= 0) {
      if (ImGui::Button("确认答案##listen_confirm", ImVec2(-1, 42)) && listenPlayable) {
        app.stopAudioPlayback();
        if (app.listenSel == question->correctIndex) {
          app.learningAnswered = true;
          app.showToast("回答正确");
        } else {
          app.listenSel = -1;
          app.learningWrongExplain = true; app.showToast("回答错误，请重新选择");
        }
      }
    } else if (app.learningAnswered) {
      const bool last = course->questions.back().id == question->id;
      const std::string nextLabel = (last ? "完成" : "下一题") + std::string("##listen_next");
      if (ImGui::Button(nextLabel.c_str(), ImVec2(-1, 42))) {
        app.stopAudioPlayback();
        if (last) { app.listenAutoId.clear(); app.finishLearning(); }
        else {
          for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
            if (course->questions[i].id == question->id) {
              app.learningQuestionId = course->questions[i + 1].id;
              break;
            }
          }
          app.listenAutoId.clear();
          app.learningAnswered = false;
          app.learningSelected = -1;
        }
      }
    }
    return;
  }
  if (question->type == "type") {
    if (app.typeLearnQuestionId != question->id) {
      app.typeLearnQuestionId = question->id;
      std::snprintf(app.typeLearnInput, sizeof(app.typeLearnInput), "%s", "");
      app.typeLearnCorrect = false;
      app.learningAnswered = false;
    }
    auto normalize = [](std::string value, bool ignoreCase, bool ignoreSpace) {
      value.erase(0, value.find_first_not_of(" \t\n\r"));
      value.erase(value.find_last_not_of(" \t\n\r") + 1);
      std::string out;
      bool space = false;
      for (char c : value) {
        if (std::isspace(static_cast<unsigned char>(c))) { space = true; continue; }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += static_cast<char>(ignoreCase ? std::tolower(static_cast<unsigned char>(c)) : c);
      }
      if (ignoreSpace) {
        std::string compact;
        for (char c : out) {
          if (std::isspace(static_cast<unsigned char>(c)) || std::ispunct(static_cast<unsigned char>(c))) continue;
          compact += c;
        }
        out = compact;
      }
      return out;
    };
    auto distance = [](const std::string& a, const std::string& b) {
      std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
      for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<int>(j);
      for (std::size_t i = 1; i <= a.size(); ++i) {
        cur[0] = static_cast<int>(i);
        for (std::size_t j = 1; j <= b.size(); ++j) {
          int cost = a[i - 1] == b[j - 1] ? 0 : 1;
          cur[j] = std::min(std::min(cur[j - 1] + 1, prev[j] + 1), prev[j - 1] + cost);
        }
        prev = cur;
      }
      return prev[b.size()];
    };
    pageTitle("LEARN", question->prompt, "输入翻译 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    bool promptStructured = false;
    for (const auto& item : question->promptItems) if (item.kind == "vocab") promptStructured = true;
    if (promptStructured) {
      ImGui::BeginGroup();
      for (const auto& item : question->promptItems) {
        if (item.kind == "vocab" && app.vocabulary) {
          const VocabEntry* entry = nullptr;
          for (const auto& candidate : app.vocabulary->entries) {
            if (candidate.id == item.vocabId) { entry = &candidate; break; }
          }
          if (entry && entry->type == "image") {
            SDL_Texture* texture = textureForImage(app.renderer,
                app.currentProjectDirectory() / pathFromUtf8(entry->image), app.imageTextures);
            if (texture) {
              ImGui::Image(reinterpret_cast<ImTextureID>(texture), ImVec2(28, 28));
              ImGui::SameLine();
            }
          } else if (entry) {
            ImGui::TextUnformatted(displayName(*entry, app.vocabulary->entries).c_str());
            ImGui::SameLine();
          }
        } else if (!item.text.empty()) {
          ImGui::TextUnformatted(item.text.c_str());
          ImGui::SameLine();
        }
      }
      ImGui::NewLine();
      ImGui::EndGroup();
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##type_learn_input", app.typeLearnInput, sizeof(app.typeLearnInput))) {
      app.learningAnswered = false;
    }
    std::string typed = normalize(app.typeLearnInput, question->ignoreCase, question->ignoreSpace);
    std::string matched;
    for (const auto& answer : question->acceptedAnswers) {
      if (typed == normalize(answer, question->ignoreCase, question->ignoreSpace)) matched = answer;
    }
    if (!matched.empty() && app.typeLearnCorrect) {
      ImGui::TextColored(ImVec4(0.08f, 0.58f, 0.28f, 1), "回答正确：%s", matched.c_str());
    }
    if (!app.typeLearnInput[0]) ImGui::TextDisabled("输入答案后确认");
    else {
      ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 58);
      const bool last = course->questions.back().id == question->id;
      std::string label = app.typeLearnCorrect ? (last ? "完成" : "下一题") : "确认答案";
      if (ImGui::Button((label + "##type_confirm").c_str(), ImVec2(-1, 42))) {
        if (app.typeLearnCorrect) {
          if (last) { app.typeLearnQuestionId.clear(); app.finishLearning(); }
          else {
            for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
              if (course->questions[i].id == question->id) {
                app.learningQuestionId = course->questions[i + 1].id;
                break;
              }
            }
            app.typeLearnQuestionId.clear();
          }
        } else if (!matched.empty()) {
          app.typeLearnCorrect = true;
          app.recordLearningAttempt(true);
          app.showToast("回答正确");
        } else {
          app.recordLearningAttempt(false);
          bool warned = false;
          if (!app.learningSelfTest) {
            for (const auto& rule : question->warn) {
              std::string match = normalize(rule.match, question->ignoreCase, question->ignoreSpace);
              bool hit = rule.kind == "has" ? typed.find(match) != std::string::npos : typed == match;
              if (hit) {
                app.showToast(rule.text.empty() ? "差一点就对了，应该是 " + rule.match : rule.text);
                warned = true;
                break;
              }
            }
            if (!warned && question->near) {
              for (const auto& answer : question->acceptedAnswers) {
                if (distance(typed, normalize(answer, question->ignoreCase, question->ignoreSpace)) <= 1) {
                  app.showToast("差一点就对了，应该是 " + answer);
                  warned = true;
                  break;
                }
              }
            }
          }
          app.learningWrongExplain = true;
          if (!warned) app.showToast("回答错误，请再试一次");
        }
      }
    }
    return;
  }
  if (question->type == "match") {
    app.ensureVocabularyLoaded();
    if (app.matchQuestionId != question->id) {
      app.matchQuestionId = question->id;
      app.matchLeftOrder.clear();
      app.matchRightOrder.clear();
      app.matchMatched.clear();
      for (int i = 0; i < static_cast<int>(question->pairs.size()); ++i) {
        app.matchLeftOrder.push_back(i);
        app.matchRightOrder.push_back(i);
      }
      std::random_device rd;
      std::mt19937 gen(rd());
      std::shuffle(app.matchLeftOrder.begin(), app.matchLeftOrder.end(), gen);
      std::shuffle(app.matchRightOrder.begin(), app.matchRightOrder.end(), gen);
      app.matchSelLeft = -1;
      app.matchSelRight = -1;
      app.learningAnswered = false;
    }
    pageTitle("LEARN", question->prompt.empty() ? question->name : question->prompt,
              "配对 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    ImGui::TextDisabled("已配对 %zu / %zu", app.matchMatched.size(), question->pairs.size());
    ImGui::BeginChild("##match_left", ImVec2(ImGui::GetWindowWidth() / 2 - 8, 260), true);
    for (int index : app.matchLeftOrder) {
      bool matched = std::find(app.matchMatched.begin(), app.matchMatched.end(), index) != app.matchMatched.end();
      bool selected = app.matchSelLeft == index;
      ImGui::PushID(index);
      if (app.drawMatchSideRow(question->pairs[index].leftItems,
                               question->pairs[index].left, selected, matched)) {
        if (!matched) {
          app.matchSelLeft = index;
          if (app.matchSelRight >= 0) {
            if (app.matchSelLeft == app.matchSelRight) {
              app.matchMatched.push_back(index);
              if (app.matchMatched.size() == question->pairs.size()) app.learningAnswered = true;
              app.showToast("配对正确");
            } else {
              app.learningWrongExplain = true; app.showToast("配对错误，请重试");
            }
            app.matchSelLeft = -1;
            app.matchSelRight = -1;
          }
        }
      }
      ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##match_right", ImVec2(ImGui::GetWindowWidth() / 2 - 8, 260), true);
    for (int index : app.matchRightOrder) {
      bool matched = std::find(app.matchMatched.begin(), app.matchMatched.end(), index) != app.matchMatched.end();
      bool selected = app.matchSelRight == index;
      ImGui::PushID(index + 1000);
      if (app.drawMatchSideRow(question->pairs[index].rightItems,
                               question->pairs[index].right, selected, matched)) {
        if (!matched) {
          app.matchSelRight = index;
          if (app.matchSelLeft >= 0) {
            if (app.matchSelLeft == app.matchSelRight) {
              app.matchMatched.push_back(index);
              if (app.matchMatched.size() == question->pairs.size()) app.learningAnswered = true;
              app.showToast("配对正确");
            } else {
              app.learningWrongExplain = true; app.showToast("配对错误，请重试");
            }
            app.matchSelLeft = -1;
            app.matchSelRight = -1;
          }
        }
      }
      ImGui::PopID();
    }
    ImGui::EndChild();
    if (app.matchMatched.size() == question->pairs.size()) {
      ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 58);
      const bool last = course->questions.back().id == question->id;
      const std::string label = last ? "完成" : "下一题";
      if (ImGui::Button((label + "##match_next").c_str(), ImVec2(-1, 42))) {
        if (last) {
          app.matchQuestionId.clear();
          app.finishLearning();
        } else {
          for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
            if (course->questions[i].id == question->id) {
              app.learningQuestionId = course->questions[i + 1].id;
              break;
            }
          }
          app.matchQuestionId.clear();
        }
      }
    }
    return;
  }
  if (question->type == "arrange") {
    app.ensureVocabularyLoaded();
    auto iequals = [](std::string a, std::string b) {
      std::transform(a.begin(), a.end(), a.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      std::transform(b.begin(), b.end(), b.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return a == b;
    };
    auto playBlockAudio = [&](const QuestionBlock& block) {
      if (!app.vocabulary) return;
      std::string needle = block.text;
      auto trimCopy = [](std::string value) {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
        value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
        return value;
      };
      needle = trimCopy(needle);
      const VocabEntry* match = nullptr;
      if (!block.vocabId.empty()) {
        match = app.vocabulary->find(block.vocabId);
      }
      if (!match) {
        for (const auto& entry : app.vocabulary->entries) {
          const std::string name = displayName(entry, app.vocabulary->entries);
          if (iequals(trimCopy(name), needle) || iequals(trimCopy(entry.text), needle)) {
            match = &entry;
            break;
          }
        }
      }
      if (match && !match->audio.empty()) {
        std::fprintf(stderr, "FORGE_LEARN blockAudio %s vocabId=%s -> %s %d..%d\n",
                     needle.c_str(), block.vocabId.c_str(), match->audio.c_str(),
                     static_cast<int>(match->audioStart), static_cast<int>(match->audioEnd));
        app.playAudioFile(match->audio, static_cast<int>(match->audioStart),
                          static_cast<int>(match->audioEnd));
      }
    };
    if (app.arrangeQuestionId != question->id) {
      app.arrangeQuestionId = question->id;
      app.arrangePool = question->blocks;
      std::random_device rd;
      std::mt19937 gen(rd());
      std::shuffle(app.arrangePool.begin(), app.arrangePool.end(), gen);
      app.arrangeSelected.clear();
      app.learningAnswered = false;
    }
    pageTitle("LEARN", question->prompt.empty() ? question->name : question->prompt,
              "词块组句 · " + course->name);
    app.drawQuestionImage(*question);
    app.drawLearningQuestionAudio(*question);
    auto answerText = [](const std::vector<QuestionBlock>& blocks) {
      std::string value;
      for (const auto& block : blocks) {
        if (!value.empty()) value += " ";
        value += block.text;
      }
      return value;
    };
    auto normalized = [](std::string value) {
      std::transform(value.begin(), value.end(), value.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      std::string out;
      bool space = false;
      for (char c : value) {
        if (std::isspace(static_cast<unsigned char>(c))) { space = true; continue; }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += c;
      }
      return out;
    };
    auto answerFromIds = [&](const std::vector<std::string>& ids) {
      std::vector<QuestionBlock> chosen;
      for (const auto& id : ids) {
        for (const auto& block : question->blocks) {
          if (block.id == id) { chosen.push_back(block); break; }
        }
      }
      return normalized(answerText(chosen));
    };
    ImGui::TextUnformatted("已选");
    for (std::size_t i = 0; i < app.arrangeSelected.size(); ++i) {
      ImGui::PushID(static_cast<int>(i));
      const bool green = app.learningAnswered;
      if (app.drawBlockChip(app.arrangeSelected[i], "##chip_selected", green, false)) {
        if (!app.learningAnswered) {
          playBlockAudio(app.arrangeSelected[i]);
          app.arrangePool.push_back(app.arrangeSelected[i]);
          app.arrangeSelected.erase(app.arrangeSelected.begin() + i);
          ImGui::PopID();
          break;
        }
      }
      ImGui::SameLine();
      ImGui::PopID();
    }
    ImGui::NewLine();
    ImGui::TextUnformatted("词块池");
    for (std::size_t i = 0; i < app.arrangePool.size(); ++i) {
      ImGui::PushID(static_cast<int>(i) + 1000);
      if (app.drawBlockChip(app.arrangePool[i], "##chip_pool", false, true)) {
        if (!app.learningAnswered) {
          playBlockAudio(app.arrangePool[i]);
          app.arrangeSelected.push_back(app.arrangePool[i]);
          app.arrangePool.erase(app.arrangePool.begin() + i);
          ImGui::PopID();
          break;
        }
      }
      ImGui::PopID();
    }
    if (!app.arrangeSelected.empty()) {
      ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 58);
      const bool last = course->questions.back().id == question->id;
      const std::string label = app.learningAnswered ? (last ? "完成" : "下一题") : "确认答案";
      if (ImGui::Button((label + "##arrange_confirm").c_str(), ImVec2(-1, 42))) {
        if (app.learningAnswered) {
          if (last) {
            app.arrangeQuestionId.clear();
            app.arrangeSelected.clear();
            app.finishLearning();
          } else {
            for (std::size_t i = 0; i + 1 < course->questions.size(); ++i) {
              if (course->questions[i].id == question->id) {
                app.learningQuestionId = course->questions[i + 1].id;
                break;
              }
            }
            app.learningAnswered = false;
            app.arrangeSelected.clear();
            app.arrangeQuestionId.clear();
          }
        } else {
          std::string answer = normalized(answerText(app.arrangeSelected));
          bool ok = false;
          if (!question->answers.empty()) {
            for (const auto& ids : question->answers) {
              if (answer == answerFromIds(ids)) { ok = true; break; }
            }
          } else {
            // Legacy fallback for questions saved before the answer-list format.
            std::vector<QuestionBlock> legacy;
            for (const auto& block : question->blocks) if (block.ok) legacy.push_back(block);
            if (!legacy.empty() && answer == normalized(answerText(legacy))) ok = true;
            if (!ok) {
              for (const auto& alt : question->alt) {
                if (answer == normalized(alt)) { ok = true; break; }
              }
            }
          }
          if (ok) {
            app.learningAnswered = true;
            if (last) app.showToast("回答正确，本课完成");
          } else {
            app.learningWrongExplain = true; app.showToast("回答错误，请重新选择");
          }
        }
      }
    }
    return;
  }
  pageTitle("LEARN", question->name, "选择正确翻译 · " + course->name);
    app.drawQuestionImage(*question);
  app.drawLearningQuestionAudio(*question);
  app.ensureVocabularyLoaded();
  PosStore posStore(app.currentProjectDirectory());
  bool wordClickedThisFrame = false;
  float sentenceEndX = 0.0f;
  if (app.vocabulary) {
    for (std::size_t si = 0; si < question->segments.size(); ++si) {
      auto& segment = question->segments[si];
      if (segment.kind == "word") {
        VocabEntry* entry = app.vocabulary->find(segment.vocabId);
        if (!entry) {
          ImGui::TextUnformatted("〔词汇已删除〕");
          if (ImGui::IsItemClicked()) app.showToast("词汇已删除");
        } else {
          const std::string name =
              entry->text.empty() ? (entry->meanings.empty() ? entry->id : entry->meanings.front())
                                  : entry->text;
          const bool isImage = entry->type == "image";
          SDL_Texture* sentenceTexture = isImage
              ? textureForImage(app.renderer,
                                app.currentProjectDirectory() / pathFromUtf8(entry->image),
                                app.imageTextures)
              : nullptr;
          if (!app.learningSelfTest && question->hintsEnabled) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.18f, 0.43f, 0.92f, 0.10f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.43f, 0.92f, 0.18f));
            bool clicked = false;
            if (isImage && sentenceTexture) {
              const float imageH = std::max(16.0f, ImGui::GetTextLineHeight() * 1.08f);
              const float imageW = std::max(imageH, imageH *
                  static_cast<float>(std::max(1, entry->imageWidth)) /
                  static_cast<float>(std::max(1, entry->imageHeight)));
              ImGui::PushID(static_cast<int>(si));
              clicked = ImGui::ImageButton("##sentence_image",
                  reinterpret_cast<ImTextureID>(sentenceTexture), ImVec2(imageW, imageH));
              ImGui::PopID();
              if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", name.c_str());
            } else {
              ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.18f, 0.43f, 0.92f, 1.0f));
              clicked = ImGui::Button(name.c_str(), ImVec2(0, 0));
            }
            ImGui::PopStyleColor(3);
            if (clicked) {
              app.learningHintId = entry->id;
              app.learningHintPos = ImGui::GetItemRectMax();
              app.learningHintJustOpened = true;
              wordClickedThisFrame = true;
              if (!entry->audio.empty()) {
                app.playAudioFile(entry->audio, static_cast<int>(entry->audioStart),
                                  static_cast<int>(entry->audioEnd));
              }
            }
            if (!isImage) {
              const ImVec2 min = ImGui::GetItemRectMin();
              const ImVec2 max = ImGui::GetItemRectMax();
              ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, max.y - 2),
                                                  ImVec2(max.x, max.y - 2),
                                                  IM_COL32(47, 111, 235, 255), 1.5f);
            }
            if (!isImage) ImGui::PopStyleColor();
          } else {
            if (isImage && sentenceTexture) {
              const float imageH = std::max(16.0f, ImGui::GetTextLineHeight() * 1.08f);
              const float imageW = std::max(imageH, imageH *
                  static_cast<float>(std::max(1, entry->imageWidth)) /
                  static_cast<float>(std::max(1, entry->imageHeight)));
              ImGui::Image(reinterpret_cast<ImTextureID>(sentenceTexture), ImVec2(imageW, imageH));
              if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", name.c_str());
            } else {
              ImGui::TextUnformatted(name.c_str());
            }
          }
          sentenceEndX = std::max(sentenceEndX, ImGui::GetItemRectMax().x);
          ImGui::SameLine(0, 4);
        }
      } else {
        std::size_t textStart = 0;
        bool endedWithNewline = false;
        while (textStart <= segment.text.size()) {
          const std::size_t newline = segment.text.find('\n', textStart);
          const std::string line = segment.text.substr(textStart, newline == std::string::npos
              ? std::string::npos : newline - textStart);
          if (!line.empty()) {
            ImGui::TextUnformatted(line.c_str());
            sentenceEndX = std::max(sentenceEndX, ImGui::GetItemRectMax().x);
          }
          if (newline == std::string::npos) break;
          ImGui::NewLine();
          endedWithNewline = true;
          textStart = newline + 1;
        }
        if (!endedWithNewline) ImGui::SameLine(0, 0);
      }
    }
    ImGui::NewLine();
    if (app.learningHintJustOpened) {
      app.learningHintPos.x = std::max(sentenceEndX + 12.0f, app.learningHintPos.x);
    }
  }
  ImGui::Separator();
  app.drawChoiceOptions(*question);
  app.drawChoiceConfirm(course, question);
  if (!app.learningSelfTest && question->hintsEnabled && !app.learningHintId.empty()) app.drawVocabHint();
}

void renderCourse(App& app) {
  Course* course = app.selectedCourse();
  if (!course) {
    if (ImGui::Button("← 结构", ImVec2(100, 30))) app.screen = App::Screen::Structure;
    ImGui::SameLine();
    ImGui::TextDisabled("课程不存在");
    return;
  }
  Chapter* chapter = app.findChapter(app.chapterId);
  Unit* unit = app.findUnit(chapter, app.unitId);
  if (ImGui::Button("← 结构", ImVec2(100, 30))) app.screen = App::Screen::Structure;
  ImGui::SameLine();
  ImGui::TextDisabled("%s  /  %s  /  %s", chapter ? chapter->name.c_str() : "",
                      unit ? unit->name.c_str() : "", course->name.c_str());
  ImGui::Spacing();
  pageTitle("COURSE", course->name, fmt("%zu 道题目 · 变更立即写入 structure.json",
                                        course->questions.size()));
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 310;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("课程资源", ImVec2(120, 34))) app.openCourseResources();
  ImGui::SameLine();
  if (ImGui::Button("＋ 新建题目", ImVec2(140, 34))) {
    app.openQuestionEditor("");
  }
  ImGui::Spacing();
  if (course->questions.empty()) {
    ImGui::Dummy(ImVec2(0, 50));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 140);
    ImGui::TextDisabled("还没有题目，新建第一道题目开始组织课程内容。");
    return;
  }
  for (std::size_t i = 0; i < course->questions.size(); ++i) {
    auto& question = course->questions[i];
    ImGui::PushID(question.id.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##question", ImVec2(0, 46), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(12, 12));
    ImGui::TextDisabled("%02zu", i + 1);
    ImGui::SameLine();
    const std::string rowTitle = question.sentence.empty() ? question.name : question.sentence;
    if (ImGui::Selectable(rowTitle.c_str(), false, 0, ImVec2(560, 0))) {
      app.openQuestionEditor(question.id);
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 150);
    if (ImGui::Button("↑", ImVec2(30, 24)) && i > 0) {
      std::swap(course->questions[i], course->questions[i - 1]);
      app.persist();
    }
    ImGui::SameLine();
    if (ImGui::Button("↓", ImVec2(30, 24)) && i + 1 < course->questions.size()) {
      std::swap(course->questions[i], course->questions[i + 1]);
      app.persist();
    }
    ImGui::SameLine();
    if (ImGui::Button("×", ImVec2(30, 24))) {
      app.openModalConfirm(App::ModalKind::ConfirmQuestion, "删除题目",
                           "确定删除「" + question.name + "」吗？", question.id);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

void renderCardDialog(App& app) {
  if (!app.cardDialog) return;
  if (!ImGui::IsPopupOpen("##card_dialog")) ImGui::OpenPopup("##card_dialog");
  ImGui::SetNextWindowSize(ImVec2(460, 0));
  if (ImGui::BeginPopupModal("##card_dialog", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::PushStyleColor(ImGuiCol_Text, app.dark ? ImVec4(0.91f, 0.93f, 0.97f, 1.0f)
                                                 : ImVec4(0.09f, 0.13f, 0.20f, 1.0f));
    ProjectSummary found;
    Structure structure;
    if (!app.store->loadProject(app.cardFolder, found, structure)) {
      ImGui::TextUnformatted("项目不存在");
      if (ImGui::Button("关闭")) app.cardDialog = false;
      ImGui::EndPopup();
      return;
    }
    ImGui::PushFont(nullptr, 21.0f);
    ImGui::TextUnformatted(found.name.c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("%s", found.courseLine.empty() ? "未设置课程线" : found.courseLine.c_str());
    ImGui::Spacing();
    ImGui::TextWrapped("选择进入方式：学习进入只读学习模式；编辑可进入项目结构。");
    ImGui::Spacing();
    if (ImGui::Button("学习", ImVec2(180, 36))) {
      app.cardDialog = false;
      if (!app.cardFolder.empty()) {
        app.folder = app.cardFolder;
        app.store->loadProject(app.folder, app.project, app.structure);
      }
      app.screen = App::Screen::Learning;
      app.learningCourseId.clear();
      app.learningQuestionId.clear();
      app.learningShowList = false;
      app.learningComplete = false;
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("编辑项目", ImVec2(180, 36))) {
      app.cardDialog = false;
      ImGui::CloseCurrentPopup();
      app.loadStructure(app.cardFolder);
    }
    ImGui::PopStyleColor();
    ImGui::EndPopup();
  }
}

void renderModal(App& app) {
  if (app.modal == App::ModalKind::None) return;
  if (!ImGui::IsPopupOpen("##forge_modal")) ImGui::OpenPopup("##forge_modal");
  ImGui::SetNextWindowSize(ImVec2(480, 0));
  if (!ImGui::BeginPopupModal("##forge_modal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
  ImGui::PushStyleColor(ImGuiCol_Text, app.dark ? ImVec4(0.91f, 0.93f, 0.97f, 1.0f)
                                               : ImVec4(0.09f, 0.13f, 0.20f, 1.0f));
  ImGui::PushFont(nullptr, 21.0f);
  ImGui::TextUnformatted(app.modalTitle.c_str());
  ImGui::PopFont();
  ImGui::Spacing();
  if (app.modal == App::ModalKind::NewProject) {
    ImGui::TextDisabled("项目名称");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##project_name", app.projectNameInput, sizeof(app.projectNameInput));
    ImGui::Spacing();
    ImGui::TextDisabled("课程线");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##project_line", app.projectLineInput, sizeof(app.projectLineInput));
  } else if (app.modal == App::ModalKind::ConfirmProject ||
             app.modal == App::ModalKind::ConfirmChapter ||
             app.modal == App::ModalKind::ConfirmUnit ||
             app.modal == App::ModalKind::ConfirmCourse ||
             app.modal == App::ModalKind::ConfirmQuestion) {
    ImGui::TextWrapped("%s", app.modalMessage.c_str());
  } else {
    ImGui::TextDisabled("名称");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##name", app.modalInput, sizeof(app.modalInput));
  }
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  const bool confirm = app.modal == App::ModalKind::ConfirmProject ||
                       app.modal == App::ModalKind::ConfirmChapter ||
                       app.modal == App::ModalKind::ConfirmUnit ||
                       app.modal == App::ModalKind::ConfirmCourse ||
                       app.modal == App::ModalKind::ConfirmQuestion;
  if (ImGui::Button("取消", ImVec2(110, 34))) {
    app.closeModal();
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_CheckMark]);
  if (ImGui::Button(confirm ? "删除" : "保存", ImVec2(120, 34))) {
    app.applyModal();
    ImGui::CloseCurrentPopup();
  }
  ImGui::PopStyleColor();
  ImGui::PopStyleColor();
  ImGui::EndPopup();
}

void renderBrowser(App& app) {
  if (!app.browserOpen) return;
  ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 820) * 0.5f,
                                 (ImGui::GetIO().DisplaySize.y - 590) * 0.5f),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(820, 590), ImGuiCond_Always);
  bool open = app.browserOpen;
  if (!ImGui::Begin("文件浏览器", &open,
                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::End();
    app.browserOpen = open;
    return;
  }
  ImGui::TextDisabled("路径（支持 Windows 盘符，例如 C:/Users/...）");
  ImGui::SetNextItemWidth(-190);
  ImGui::InputText("##path", app.browserPathInput, sizeof(app.browserPathInput));
  ImGui::SameLine();
  if (ImGui::Button("跳转", ImVec2(80, 30))) app.navigateBrowser(pathFromUtf8(app.browserPathInput));
  ImGui::SameLine();
  if (ImGui::Button("上级", ImVec2(80, 30))) {
    if (app.browserDir.has_parent_path()) app.navigateBrowser(app.browserDir.parent_path());
  }
  ImGui::Spacing();
  ImGui::BeginChild("##browser_dirs", ImVec2(360, 250), ImGuiChildFlags_Borders);
  for (const auto& entry : app.browserEntries) {
    if (!entry.directory) continue;
    if (ImGui::Selectable(("[D] " + entry.name).c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        app.navigateBrowser(app.browserDir / pathFromUtf8(entry.name));
      }
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("##browser_files", ImVec2(0, 250), ImGuiChildFlags_Borders);
  for (const auto& entry : app.browserEntries) {
    if (entry.directory) continue;
    if (ImGui::Selectable(entry.name.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
      std::snprintf(app.browserFileInput, sizeof(app.browserFileInput), "%s", entry.name.c_str());
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) app.applyBrowser();
    }
  }
  ImGui::EndChild();
  ImGui::Spacing();
  ImGui::TextDisabled(app.browserMode == App::BrowserMode::ExportConlang
                          ? "保存为 .conlang"
                          : app.browserMode == App::BrowserMode::ImportFont
                                ? "选择 TTF/OTF/TTC 字体"
                                : app.browserMode == App::BrowserMode::ImportImage
                                      ? "选择 PNG/JPG/JPEG/WEBP/BMP"
                                      : app.browserMode == App::BrowserMode::ImportAudio
                                            ? "选择 WAV/MP3/OGG/M4A/FLAC"
                                            : app.browserMode == App::BrowserMode::ImportLexicon
                                                  ? "选择 Lexicon .jsonl/.json/.txt 词表"
                                                  : "选择 .conlang 文件");
  ImGui::SetNextItemWidth(-150);
  ImGui::InputText("##filename", app.browserFileInput, sizeof(app.browserFileInput));
  ImGui::SameLine();
  if (ImGui::Button(app.browserMode == App::BrowserMode::ExportConlang ? "保存" : "打开",
                    ImVec2(120, 34))) app.applyBrowser();
  if (!app.browserError.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.8f, 0.2f, 0.2f, 1.0f));    ImGui::TextWrapped("%s", app.browserError.c_str());
    ImGui::PopStyleColor();
  }
  if (ImGui::Button("取消", ImVec2(110, 34))) {
    app.browserOpen = false;
    app.optionImageImportPending = false;
    open = false;
  }
  ImGui::End();
  if (!open) app.browserOpen = false;
  if (!app.browserOpen && app.browserMode == App::BrowserMode::ImportImage) {
    app.optionImageImportPending = false;
  }
  app.browserOpen = open;
}

void drawToast(App& app) {
  if (app.toastText.empty() || ImGui::GetTime() > app.toastUntil) return;
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  const ImVec2 textSize = ImGui::CalcTextSize(app.toastText.c_str());
  ImVec2 position((display.x - textSize.x) * 0.5f - 16, display.y - 70);
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  draw->AddRectFilled(ImVec2(position.x, position.y - 8),
                      ImVec2(position.x + textSize.x + 32, position.y + textSize.y + 8),
                      IM_COL32(23, 32, 51, 238), 10.0f);
  draw->AddText(ImGui::GetFont(), 18.0f, ImVec2(position.x + 16, position.y),
                IM_COL32(255, 255, 255, 255), app.toastText.c_str());
}

void renderResourcesWithPhase2(App& app);
void renderCourseVocabHints(App& app);
void renderVocabulary(App& app);
void renderVocabularyEditor(App& app);
void renderQuestionEditor(App& app);
void renderLearning(App& app);
void renderFonts(App& app);
void renderImages(App& app);
void renderImageModals(App& app);
void renderAudios(App& app);
void renderAudioModals(App& app);
void renderPos(App& app);
void renderPosEditor(App& app);
void renderPicker(App& app);
void renderLexiconDuplicateModal(App& app);

void renderFrame(App& app) {
  if (app.audioPlaying && ImGui::GetTime() >= app.audioPlayDeadline) app.stopAudioPlayback();
  ImGui_ImplSDLRenderer2_NewFrame();
  ImGui_ImplSDL2_NewFrame();
  ImGui::NewFrame();

  ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, app.dark ? ImVec4(0.063f, 0.090f, 0.133f, 1.0f)
                                                     : ImVec4(0.933f, 0.945f, 0.965f, 1.0f));
  ImGui::Begin("##root", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
  topBar(app);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_WindowBg]);
  ImGui::BeginChild("##content", ImVec2(0, -36), ImGuiChildFlags_None,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar);
  ImGui::SetCursorPos(ImVec2(30, 20));
  ImGui::BeginGroup();
  switch (app.screen) {
    case App::Screen::Home: renderHome(app); break;
    case App::Screen::Structure: renderStructure(app); break;
    case App::Screen::Course: renderCourse(app); break;
    case App::Screen::Resources: renderResourcesWithPhase2(app); break;
    case App::Screen::Vocabulary: renderVocabulary(app); break;
    case App::Screen::VocabularyEditor: renderVocabularyEditor(app); break;
    case App::Screen::Fonts: renderFonts(app); break;
    case App::Screen::Images: renderImages(app); break;
    case App::Screen::Audios: renderAudios(app); break;
    case App::Screen::Pos: renderPos(app); break;
    case App::Screen::QuestionEditor: renderQuestionEditor(app); break;
    case App::Screen::Learning: renderLearning(app); break;
    case App::Screen::VocabHints: renderCourseVocabHints(app); break;
    case App::Screen::Help: renderHelp(app); break;
  }
  ImGui::EndGroup();
  ImGui::EndChild();
  ImGui::PopStyleColor();
  footer(app);
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();

  if (app.screen == App::Screen::QuestionEditor) app.drawOptionImagePicker();
  renderCardDialog(app);
  renderModal(app);
  renderBrowser(app);
  renderImageModals(app);
  renderAudioModals(app);
  renderPosEditor(app);
  renderPicker(app);
  renderLexiconDuplicateModal(app);
  drawToast(app);

  ImGui::Render();
  ImVec4 bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
  SDL_SetRenderDrawColor(app.renderer, static_cast<Uint8>(bg.x * 255),
                         static_cast<Uint8>(bg.y * 255), static_cast<Uint8>(bg.z * 255), 255);
  SDL_RenderClear(app.renderer);
  ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), app.renderer);
  SDL_RenderPresent(app.renderer);
}

bool saveScreenshot(App& app, const fs::path& output) {
  int width = 0;
  int height = 0;
  if (SDL_GetRendererOutputSize(app.renderer, &width, &height) != 0 || width <= 0 || height <= 0) {
    return false;
  }
  std::vector<Uint32> pixels(static_cast<std::size_t>(width) * height);
  if (SDL_RenderReadPixels(app.renderer, nullptr, SDL_PIXELFORMAT_ARGB8888,
                           pixels.data(), width * 4) != 0) {
    return false;
  }
  SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormatFrom(
      pixels.data(), width, height, 32, width * 4, SDL_PIXELFORMAT_ARGB8888);
  if (!surface) return false;
  std::error_code ec;
  fs::create_directories(output.parent_path(), ec);
  const int result = IMG_SavePNG(surface, utf8(output).c_str());
  SDL_FreeSurface(surface);
  return result == 0;
}

bool zipContains(const fs::path& file, const std::vector<std::string>& required) {
  std::ifstream input(file, std::ios::binary);
  if (!input) return false;
  std::ostringstream buffer;
  buffer << input.rdbuf();
  std::string bytes = buffer.str();
  mz_zip_archive zip{};
  if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) return false;
  std::set<std::string> names;
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
    mz_zip_archive_file_stat stat{};
    if (mz_zip_reader_file_stat(&zip, i, &stat) && !stat.m_is_directory) {
      names.insert(stat.m_filename);
    }
  }
  mz_zip_reader_end(&zip);
  for (const auto& name : required) {
    if (!names.count(name)) return false;
  }
  return true;
}

bool zipContainsPrefix(const fs::path& file, const std::string& prefix) {
  std::ifstream input(file, std::ios::binary);
  if (!input) return false;
  std::ostringstream buffer;
  buffer << input.rdbuf();
  std::string bytes = buffer.str();
  mz_zip_archive zip{};
  if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) return false;
  bool found = false;
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
    mz_zip_archive_file_stat stat{};
    if (mz_zip_reader_file_stat(&zip, i, &stat) && !stat.m_is_directory &&
        std::string(stat.m_filename).rfind(prefix, 0) == 0) {
      found = true;
      break;
    }
  }
  mz_zip_reader_end(&zip);
  return found;
}

int runSmoke(App& app, const fs::path& outputDir) {
  std::error_code ec;
  fs::create_directories(outputDir, ec);
  app.refreshProjects();
  const std::string targetName = "桌面测试";
  const ProjectSummary* existing = nullptr;
  for (const auto& project : app.projects) {
    if (project.name == targetName) { existing = &project; break; }
  }
  bool created = false;
  if (!existing) {
    ProjectSummary createdProject = app.store->createProject(targetName, "Nortu 自由语");
    if (createdProject.folder.empty()) {
      SDL_Log("smoke: create project failed");
      return 1;
    }
    created = true;
    app.refreshProjects();
    app.loadStructure(createdProject.folder);
    app.structure.chapters.push_back({Store::newUuid(), "第一章", {}});
    Unit unit{Store::newUuid(), "第一单元", {}};
    Course course{Store::newUuid(), "第一课", {}};
    course.questions.push_back({Store::newUuid(), "题目一"});
    course.questions.push_back({Store::newUuid(), "题目二"});
    unit.courses.push_back(course);
    app.structure.chapters[0].units.push_back(unit);
    app.persist();
    app.loadStructure(createdProject.folder);
  } else {
    app.loadStructure(existing->folder);
  }
  app.chapterId = app.structure.chapters.empty() ? "" : app.structure.chapters[0].id;
  app.unitId = app.structure.chapters.empty() || app.structure.chapters[0].units.empty()
                   ? "" : app.structure.chapters[0].units[0].id;
  app.courseId = app.structure.chapters.empty() || app.structure.chapters[0].units.empty() ||
                         app.structure.chapters[0].units[0].courses.empty()
                     ? "" : app.structure.chapters[0].units[0].courses[0].id;
  app.refreshProjects();
  app.screen = App::Screen::Home;
  renderFrame(app);
  bool ok = saveScreenshot(app, outputDir / "home.png");
  app.screen = App::Screen::Structure;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "structure.png") && ok;
  app.screen = App::Screen::Course;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "course.png") && ok;
  app.screen = App::Screen::Resources;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "resources.png") && ok;
  app.openBrowser(App::BrowserMode::ImportConlang);
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "browser.png") && ok;
  app.browserOpen = false;
  renderFrame(app);
  app.refreshProjects();
  if (app.projects.empty()) {
    SDL_Log("smoke: no projects after create");
    return 1;
  }
  app.folder = app.projects.front().folder;
  app.store->loadProject(app.folder, app.project, app.structure);
  app.chapterId = app.structure.chapters.empty() ? "" : app.structure.chapters[0].id;
  app.unitId = app.structure.chapters.empty() || app.structure.chapters[0].units.empty()
                   ? "" : app.structure.chapters[0].units[0].id;
  app.courseId = app.structure.chapters.empty() || app.structure.chapters[0].units.empty() ||
                         app.structure.chapters[0].units[0].courses.empty()
                     ? "" : app.structure.chapters[0].units[0].courses[0].id;

  bool vocabOk = false;
  bool fontOk = false;
  bool invalidFontRejected = false;
  bool invalidFontNoResidue = false;
  SDL_Log("phase2: load vocab");
  app.loadVocabularyData();
  SDL_Log("phase2: vocab loaded entries=%zu", app.vocabulary ? app.vocabulary->entries.size() : 0);
  if (app.vocabulary) {
    VocabEntry* apple = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      for (const auto& code : entry.codes) if (code == "aaa") apple = &entry;
    }
    if (!apple) {
      VocabEntry entry;
      entry.id = Store::newUuid();
      entry.type = "text";
      entry.text = "apple";
      entry.meanings = {"苹果"};
      entry.codes = {"aaa"};
      entry.createdAt = entry.updatedAt = 1794400000000;
      app.vocabulary->entries.push_back(entry);
      apple = &app.vocabulary->entries.back();
    }
    const std::string appleId = apple ? apple->id : "";
    VocabEntry* unicode = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      if (entry.type == "unicode" && !entry.codepoints.empty()) unicode = &entry;
    }
    if (!unicode) {
      VocabEntry entry;
      entry.id = Store::newUuid();
      entry.type = "unicode";
      entry.meanings = {"Unicode 示例"};
      entry.codes = {"u12"};
      entry.codepoints = {"12ab", "34cd"};
      entry.createdAt = entry.updatedAt = 1794400000001;
      app.vocabulary->entries.push_back(entry);
      unicode = &app.vocabulary->entries.back();
    }
    const std::string unicodeId = unicode ? unicode->id : "";
    bool hasCombo = false;
    for (const auto& entry : app.vocabulary->entries) if (entry.type == "combo") hasCombo = true;
    if (!hasCombo && apple && unicode) {
      VocabEntry entry;
      entry.id = Store::newUuid();
      entry.type = "combo";
      entry.meanings = {"组合示例"};
      entry.codes = {"combo"};
      entry.parts = {appleId, unicodeId};
      entry.createdAt = entry.updatedAt = 1794400000002;
      app.vocabulary->entries.push_back(entry);
    }
    vocabOk = app.vocabulary->save();
    SDL_Log("phase2: vocab saved ok=%d", vocabOk ? 1 : 0);
    app.loadVocabularyData();
    SDL_Log("phase2: vocab reloaded entries=%zu", app.vocabulary ? app.vocabulary->entries.size() : 0);
  }
  if (app.fonts) {
    if (app.fonts->fonts.empty() && fs::exists("/usr/share/fonts/noto/NotoSerif-Regular.ttf")) {
      FontEntry imported;
      std::string error;
      if (app.fonts->importFont(pathFromUtf8("/usr/share/fonts/noto/NotoSerif-Regular.ttf"),
                                "Noto Serif", imported, error)) {
        app.fonts->setActive(imported.id);
      }
    }
    if (!app.fonts->activeFileValid() && !app.fonts->fonts.empty()) {
      app.fonts->setActive(app.fonts->fonts.front().id);
    }
    fontOk = app.fonts->activeFileValid();
    SDL_Log("phase2: fonts=%zu active=%s valid=%d", app.fonts->fonts.size(),
            app.fonts->active.c_str(), fontOk ? 1 : 0);
    const fs::path badFont = outputDir / "bad.ttf";
    {
      std::ofstream bad(badFont, std::ios::binary);
      bad << "not a font";
    }
    FontStore probe(app.store->projectDirectory(app.folder));
    const std::size_t beforeFonts = probe.fonts.size();
    FontEntry badImported;
    std::string badFontError;
    invalidFontRejected = !probe.importFont(badFont, "Bad", badImported, badFontError);
    invalidFontNoResidue = probe.fonts.size() == beforeFonts;
    SDL_Log("phase2: invalid font rejected=%d no_residue=%d", invalidFontRejected ? 1 : 0,
            invalidFontNoResidue ? 1 : 0);
    app.loadVocabularyData();
    SDL_Log("phase2: font loaded");
  }
  if (app.vocabulary) {
    SDL_Log("phase2: render vocabulary");
    app.screen = App::Screen::Resources;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "resources.png") && ok;
    app.screen = App::Screen::Vocabulary;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocabulary.png") && ok;
    if (!app.vocabulary->entries.empty()) {
      app.editVocabulary(app.vocabulary->entries.front().id);
      app.screen = App::Screen::VocabularyEditor;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocabulary-editor.png") && ok;
      const VocabEntry* unicodeEntry = nullptr;
      for (const auto& entry : app.vocabulary->entries) if (entry.type == "unicode") unicodeEntry = &entry;
      if (unicodeEntry) {
        app.editVocabulary(unicodeEntry->id);
        app.screen = App::Screen::VocabularyEditor;
        renderFrame(app);
        ok = saveScreenshot(app, outputDir / "font-vocab.png") && ok;
      }
      const VocabEntry* comboEntry = nullptr;
      for (const auto& entry : app.vocabulary->entries) if (entry.type == "combo") comboEntry = &entry;
      if (comboEntry) {
        app.editVocabulary(comboEntry->id);
        app.screen = App::Screen::VocabularyEditor;
        app.openPicker();
        std::snprintf(app.pickerSearch, sizeof(app.pickerSearch), "%s", "aaa");
        renderFrame(app);
        ok = saveScreenshot(app, outputDir / "picker.png") && ok;
        app.pickerOpen = false;
      }
    }
  }
  app.screen = App::Screen::Fonts;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "fonts.png") && ok;

  SDL_Surface* testSurface = SDL_CreateRGBSurfaceWithFormat(0, 80, 60, 32,
                                                            SDL_PIXELFORMAT_ARGB8888);
  if (testSurface) {
    SDL_FillRect(testSurface, nullptr, SDL_MapRGBA(testSurface->format, 40, 120, 200, 255));
    IMG_SavePNG(testSurface, utf8(outputDir / "test-image.png").c_str());
    SDL_FreeSurface(testSurface);
  }
  app.ensureImagesLoaded();
  bool imagesOk = false;
  bool imageRefOk = false;
  bool referencedDeleteBlocked = false;
  bool unusedDeleted = false;
  bool cropOk = false;
  bool drawOk = false;
  bool invalidImageRejected = false;
  bool invalidImageNoResidue = false;
  bool pendingCleanup = false;
  bool unregisteredListed = false;
  bool imageVocabSave = false;
  std::string managedImageId;
  std::string managedImageFile;
  if (app.imageStore) {
    ImageEntry* existingImage = nullptr;
    for (auto& image : app.imageStore->images) {
      if (image.code == "img1" || image.name == "测试图") existingImage = &image;
    }
    ImageEntry importedImage;
    std::string imageError;
    if (existingImage) {
      importedImage = *existingImage;
    } else if (app.imageStore->importImage(outputDir / "test-image.png", "测试图",
                                           importedImage, imageError)) {
      app.imageStore->setCode(importedImage.id, "img1");
    }
    if (!importedImage.id.empty()) {
      managedImageId = importedImage.id;
      managedImageFile = importedImage.file;
      imagesOk = true;
    }
    if (app.vocabulary && imagesOk) {
      VocabEntry* imageVocab = nullptr;
      for (auto& entry : app.vocabulary->entries) {
        if (entry.type == "image" && entry.image == managedImageFile) imageVocab = &entry;
      }
      if (!imageVocab) {
        VocabEntry entry;
        entry.id = Store::newUuid();
        entry.type = "image";
        entry.meanings = {"测试图片词"};
        entry.codes = {"imgword"};
        entry.image = managedImageFile;
        entry.imageWidth = importedImage.width;
        entry.imageHeight = importedImage.height;
        entry.createdAt = entry.updatedAt = 1794400000003;
        app.vocabulary->entries.push_back(entry);
        app.vocabulary->save();
        app.loadVocabularyData();
      }
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.type == "image" && entry.image == managedImageFile) imageRefOk = true;
      }
    }
    ImageEntry unusedImage;
    if (app.imageStore->importImage(outputDir / "test-image.png", "未引用图", unusedImage,
                                    imageError)) {
      unusedDeleted = app.imageStore->deleteImage(unusedImage.id, imageError) &&
                      !fs::exists(app.imageStore->resolveFile(unusedImage.file));
    }
    if (imagesOk) {
      referencedDeleteBlocked = imageRefOk && app.imageStore->find(managedImageId) != nullptr;
      fs::path unregistered = app.currentProjectDirectory() / "resources" / "images" / "unregistered.png";
      std::error_code copyEc;
      fs::copy_file(outputDir / "test-image.png", unregistered,
                    fs::copy_options::overwrite_existing, copyEc);
      unregisteredListed = app.imageStore->unregisteredFiles().size() >= 1;
    }
  }
  app.screen = App::Screen::Images;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "images.png") && ok;
  if (!managedImageId.empty()) {
    app.openImageCode(managedImageId);
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "image-edit-code.png") && ok;
    app.imageCodeOpen = false;
  }
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "image-used-by-vocab.png") && ok;
  if (app.vocabulary) {
    const VocabEntry* imageVocab = nullptr;
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.type == "image" && entry.image == managedImageFile) imageVocab = &entry;
    }
    if (imageVocab) {
      app.editVocabulary(imageVocab->id);
      app.screen = App::Screen::VocabularyEditor;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-image-editor.png") && ok;
      app.saveEditedVocabulary();
      imageVocabSave = true;
    }
  }
  app.loadCropSource(outputDir / "test-image.png");
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "image-crop.png") && ok;
  if (app.cropOpen) {
    app.applyCrop();
    cropOk = !app.pendingImagePath.empty() && fs::exists(app.pendingImagePath);
    app.deletePendingImage();
  }
  if (app.vocabulary) {
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.type == "image" && entry.image == managedImageFile) {
        app.editVocabulary(entry.id);
        app.screen = App::Screen::VocabularyEditor;
        break;
      }
    }
  }
  app.drawPresetWidth = 300;
  app.drawPresetHeight = 200;
  app.startDrawing();
  if (app.drawCanvas.surface) {
    DrawStroke strokeA;
    strokeA.points = {ImVec2(40, 50), ImVec2(120, 80), ImVec2(180, 60)};
    DrawStroke strokeB;
    strokeB.points = {ImVec2(60, 150), ImVec2(220, 120)};
    app.drawCanvas.strokes = {strokeA, strokeB};
    canvasReplay(app.drawCanvas);
    app.toastText.clear();
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "image-draw.png") && ok;
    canvasUndo(app.drawCanvas);
    canvasRedo(app.drawCanvas);
    drawOk = canvasSavePng(app.drawCanvas, outputDir / "hand.png");
    if (drawOk) {
      int handW = 0;
      int handH = 0;
      drawOk = loadImageSize(outputDir / "hand.png", handW, handH) &&
               handW == 300 && handH == 200;
      SDL_Surface* handSurface = IMG_Load(utf8(outputDir / "hand.png").c_str());
      if (handSurface) {
        Uint8 r = 0, g = 0, b = 0, a = 0;
        SDL_GetRGBA(*static_cast<Uint32*>(handSurface->pixels), handSurface->format, &r, &g, &b, &a);
        drawOk = drawOk && a == 0;
        SDL_FreeSurface(handSurface);
      }
    }
  }
  app.closeDrawing();
  const fs::path badImage = outputDir / "bad.png";
  {
    std::ofstream bad(badImage, std::ios::binary);
    bad << "not an image";
  }
  if (app.imageStore) {
    const std::size_t beforeBadImages = app.imageStore->images.size();
    ImageEntry badEntry;
    std::string badImageError;
    invalidImageRejected = !app.imageStore->importImage(badImage, "坏图", badEntry, badImageError);
    invalidImageNoResidue = app.imageStore->images.size() == beforeBadImages;
  }
  {
    fs::path pending = outputDir / "pending-test.png";
    SDL_Surface* pendingSurface = SDL_CreateRGBSurfaceWithFormat(0, 32, 32, 32,
                                                                 SDL_PIXELFORMAT_ARGB8888);
    if (pendingSurface) {
      IMG_SavePNG(pendingSurface, utf8(pending).c_str());
      SDL_FreeSurface(pendingSurface);
      app.pendingImagePath = utf8(pending);
      app.deletePendingImage();
      pendingCleanup = !fs::exists(pending);
    }
  }
  std::vector<Uint8> testPcm(static_cast<std::size_t>(44100 * 1.5) * 2, 0);
  writeWavFile(outputDir / "test.wav", testPcm, 44100, 1);
  app.ensureAudioLoaded();
  bool audioOk = false;
  bool audioRefOk = false;
  bool audioDeleteBlocked = false;
  bool unusedAudioDeleted = false;
  bool audioTrimOk = false;
  bool audioRecordGraceful = false;
  bool invalidAudioRejected = false;
  bool invalidAudioNoResidue = false;
  bool audioPendingCleanup = false;
  bool unregisteredAudioListed = false;
  bool audioVocabSave = false;
  std::string managedAudioId;
  std::string managedAudioFile;
  if (app.audioStore) {
    AudioEntry* existingAudio = nullptr;
    for (auto& audio : app.audioStore->audios) {
      if (audio.code == "aud1" || audio.name == "测试音频") existingAudio = &audio;
    }
    AudioEntry importedAudio;
    std::string audioError;
    if (existingAudio) {
      importedAudio = *existingAudio;
    } else if (app.audioStore->importAudio(outputDir / "test.wav", "测试音频",
                                           importedAudio, audioError)) {
      app.audioStore->setCode(importedAudio.id, "aud1");
    }
    if (!importedAudio.id.empty()) {
      managedAudioId = importedAudio.id;
      managedAudioFile = importedAudio.file;
      audioOk = importedAudio.duration >= 1400;
    }
    if (app.vocabulary && audioOk) {
      VocabEntry* audioVocab = nullptr;
      for (auto& entry : app.vocabulary->entries) {
        if (entry.type == "text" && entry.text == "apple") audioVocab = &entry;
      }
      if (audioVocab) {
        audioVocab->audio = managedAudioFile;
        audioVocab->audioStart = 200.0;
        audioVocab->audioEnd = 1200.0;
        audioVocab->audioDuration = importedAudio.duration;
        audioVocab->updatedAt = 1794400000004;
        const double trimStart = audioVocab->audioStart;
        const double trimEnd = audioVocab->audioEnd;
        app.vocabulary->save();
        app.loadVocabularyData();
        audioRefOk = true;
        audioTrimOk = trimEnd - trimStart >= 100.0;
      }
    }
    AudioEntry unusedAudio;
    if (app.audioStore->importAudio(outputDir / "test.wav", "未引用音频", unusedAudio,
                                    audioError)) {
      unusedAudioDeleted = app.audioStore->deleteAudio(unusedAudio.id, audioError) &&
                           !fs::exists(app.audioStore->resolveFile(unusedAudio.file));
    }
    if (audioOk) {
      audioDeleteBlocked = audioRefOk && app.audioStore->find(managedAudioId) != nullptr;
      fs::path unregistered = app.currentProjectDirectory() / "resources" / "audio" / "unregistered.wav";
      std::error_code copyEc;
      fs::copy_file(outputDir / "test.wav", unregistered, fs::copy_options::overwrite_existing,
                    copyEc);
      unregisteredAudioListed = app.audioStore->unregisteredFiles().size() >= 1;
    }
  }
  app.screen = App::Screen::Audios;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "audios.png") && ok;
  if (!managedAudioId.empty()) {
    app.openAudioCode(managedAudioId);
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "audio-edit-code.png") && ok;
    app.audioCodeOpen = false;
  }
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "audio-used-by-vocab.png") && ok;
  if (app.vocabulary) {
    const VocabEntry* audioVocab = nullptr;
    for (const auto& entry : app.vocabulary->entries) {
      if (!entry.audio.empty() && entry.audio == managedAudioFile) audioVocab = &entry;
    }
    if (audioVocab) {
      app.editVocabulary(audioVocab->id);
      app.screen = App::Screen::VocabularyEditor;
      app.focusAudioSection = true;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-audio.png") && ok;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "audio-trim.png") && ok;
      app.saveEditedVocabulary();
      audioVocabSave = true;
      app.focusAudioSection = false;
    }
  }
  app.startRecording();
  audioRecordGraceful = !app.recording;
  if (app.recording) {
    app.stopRecording();
    audioRecordGraceful = !app.recording;
    app.deletePendingAudio();
  }
  app.toastText.clear();
  const fs::path badAudio = outputDir / "bad.wav";
  {
    std::ofstream bad(badAudio, std::ios::binary);
    bad << "not audio";
  }
  if (app.audioStore) {
    const std::size_t beforeBadAudio = app.audioStore->audios.size();
    AudioEntry badAudioEntry;
    std::string badAudioError;
    invalidAudioRejected = !app.audioStore->importAudio(badAudio, "坏音频", badAudioEntry,
                                                        badAudioError);
    invalidAudioNoResidue = app.audioStore->audios.size() == beforeBadAudio;
  }
  {
    fs::path pending = outputDir / "pending-audio.wav";
    std::ofstream pendingFile(pending, std::ios::binary);
    pendingFile << "pending";
    pendingFile.close();
    app.pendingAudioPath = utf8(pending);
    app.deletePendingAudio();
    audioPendingCleanup = !fs::exists(pending);
  }
  app.ensurePosLoaded();
  bool posOk = false;
  bool posDeleteOk = false;
  std::string nounId;
  std::string verbId;
  if (app.posStore) {
    auto findByDisplayName = [&](const std::string& name) -> PosEntry* {
      for (auto& entry : app.posStore->entries) {
        if (entry.name == name) return &entry;
      }
      return nullptr;
    };
    if (!findByDisplayName("名词")) app.posStore->create("名词", "表示人、事物、地点等", "n");
    if (!findByDisplayName("动词")) app.posStore->create("动词", "表示动作或状态", "v");
    app.posStore->load();
    PosEntry* noun = findByDisplayName("名词");
    PosEntry* verb = findByDisplayName("动词");
    if (noun) nounId = noun->id;
    if (verb) verbId = verb->id;
    if (noun) app.posStore->update(noun->id, "名词", "表示人、事物、地点等", "n");
    if (verb) app.posStore->update(verb->id, "动词", "表示动作或状态", "v");
    PosEntry* temp = app.posStore->create("待删除词性", "临时", "tmp");
    if (temp) posDeleteOk = app.posStore->remove(temp->id);
    app.posStore->load();
    posOk = !nounId.empty() && !verbId.empty() && app.posStore->find(nounId) &&
            app.posStore->find(verbId);
  }
  app.screen = App::Screen::Pos;
  renderFrame(app);
  ok = saveScreenshot(app, outputDir / "pos.png") && ok;
  if (!nounId.empty()) {
    app.openPosEditor(nounId);
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "pos-editor.png") && ok;
    app.posEditorOpen = false;
  }
  bool posMeaningsOk = false;
  bool oldVocabCompat = false;
  bool emptyGroupBlocked = false;
  bool posDeleteUnknown = false;
  bool phoneticOk = false;
  bool oldPhoneticCompat = false;
  bool lexiconOk = false;
  bool lexiconMergeOk = false;
  bool lexiconPerwordOk = false;
  bool pickerCrossPageOk = false;
  bool lexiconPromptOk = false;
  bool lexiconUnicodeOk = false;
  bool questionOk = false;
  bool learningOk = false;
  bool lexiconDuplicateOk = false;
  bool lexiconOverwriteOk = false;
  bool lexiconBadLineOk = false;
  bool lexiconId9Ok = false;
  std::string lexiconNizId;
  std::string multiVocabId;
  if (app.vocabulary && !nounId.empty() && !verbId.empty()) {
    VocabEntry* multi = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      if (entry.type == "text" && entry.text == "banana") multi = &entry;
    }
    if (!multi) {
      VocabEntry entry;
      entry.id = Store::newUuid();
      entry.type = "text";
      entry.text = "banana";
      entry.meanings = {"香蕉", "动作"};
      entry.posMeanings = {{nounId, {"香蕉"}}, {verbId, {"动作"}}};
      entry.codes = {"mp"};
      entry.createdAt = entry.updatedAt = 1794400000003;
      app.vocabulary->entries.push_back(entry);
      multi = &app.vocabulary->entries.back();
    }
    multiVocabId = multi->id;
    vocabOk = app.vocabulary->save() && vocabOk;
    app.loadVocabularyData();
    multi = app.vocabulary->find(multiVocabId);
    posMeaningsOk = multi && multi->posMeanings.size() == 2 &&
                    multi->meanings.size() == 2 &&
                    multi->posMeanings[0].posId == nounId &&
                    multi->posMeanings[1].posId == verbId;
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.text == "apple" && entry.posMeanings.empty() &&
          !entry.meanings.empty() && entry.meanings.front() == "苹果") {
        oldVocabCompat = true;
      }
    }
    app.screen = App::Screen::Vocabulary;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocab-pos.png") && ok;
    if (multi && !nounId.empty()) {
      VocabEntry backup = app.editEntry;
      app.editEntry.posMeanings = {{nounId, {""}}};
      std::string validationError;
      emptyGroupBlocked = !app.validateEditMeanings(&validationError) &&
                          validationError.find("名词") != std::string::npos;
      app.editEntry = backup;
    }
    if (multi && !verbId.empty()) {
      VocabEntry* stored = app.vocabulary->find(multi->id);
      const std::string unknownId = Store::newUuid();
      if (stored) stored->posMeanings.push_back({unknownId, {"orphan"}});
      app.editVocabulary(multi->id);
      posDeleteUnknown = app.findPosMeaning(unknownId) == nullptr &&
                         app.editEntry.posMeanings.size() == 2;
      if (stored) {
        stored->posMeanings.erase(
            std::remove_if(stored->posMeanings.begin(), stored->posMeanings.end(),
                           [&](const PosMeaning& group) { return group.posId == unknownId; }),
            stored->posMeanings.end());
      }
    }
    if (multi) {
      app.editVocabulary(multi->id);
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-pos-editor.png") && ok;
      const VocabEntry* appleEntry = nullptr;
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.text == "apple") appleEntry = &entry;
      }
      if (appleEntry) app.editVocabulary(appleEntry->id);
      app.openPicker();
      std::snprintf(app.pickerSearch, sizeof(app.pickerSearch), "%s", "香蕉");
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-pos-picker.png") && ok;
      app.pickerOpen = false;
    }
  }
  if (app.vocabulary) {
    VocabEntry* phoneticEntry = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      if (entry.text == "banana") phoneticEntry = &entry;
    }
    if (phoneticEntry) {
      const std::string phoneticId = phoneticEntry->id;
      phoneticEntry->phonetic = "/ˈæp.əl/";
      vocabOk = app.vocabulary->save() && vocabOk;
      app.loadVocabularyData();
      const VocabEntry* reloaded = app.vocabulary->find(phoneticId);
      phoneticOk = reloaded && reloaded->phonetic == "/ˈæp.əl/";
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.text == "apple" && entry.phonetic.empty()) oldPhoneticCompat = true;
      }
      app.screen = App::Screen::Vocabulary;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-phonetic.png") && ok;
    }
  }
  const fs::path lexiconSample = "/tmp/lexicon-sample.jsonl";
  if (fs::exists(lexiconSample) && app.vocabulary && app.posStore) {
    const std::size_t beforePromptEntries = app.vocabulary->entries.size();
    const std::size_t beforePromptPos = app.posStore->entries.size();
    LexiconImportSummary askSummary;
    std::string askError;
    const bool askImport = importLexiconJsonl(
        lexiconSample, app.store->projectDirectory(app.folder),
        LexiconImportMode::Merge, nullptr, askSummary, askError);
    lexiconPromptOk = askImport && askSummary.needsDuplicateChoice &&
                      askSummary.duplicateGroups == 2 && askSummary.added == 0 &&
                      askSummary.duplicates == 0 &&
                      app.vocabulary->entries.size() == beforePromptEntries &&
                      app.posStore->entries.size() == beforePromptPos;
    if (lexiconPromptOk) {
      app.pendingLexiconFile = lexiconSample;
      app.pendingLexiconMode = LexiconImportMode::Merge;
      app.pendingDuplicateGroupList = askSummary.duplicateGroupList;
      app.pendingDuplicateChoices.clear();
      for (const auto& group : askSummary.duplicateGroupList) {
        app.pendingDuplicateChoices[group.key] = group.text == "e"
                ? LexiconDuplicateChoice::Merge : LexiconDuplicateChoice::KeepFirst;
      }
      app.lexiconDuplicatePrompt = true;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-duplicate-perword.png") && ok;
      ok = saveScreenshot(app, outputDir / "vocab-internal-duplicate.png") && ok;
      app.lexiconDuplicatePrompt = false;
    }

    std::map<std::string, LexiconDuplicateChoice> mixedChoices = {
        {"e", LexiconDuplicateChoice::Merge},
        {"u", LexiconDuplicateChoice::KeepFirst},
    };
    LexiconImportSummary summary;
    std::string lexiconError;
    const bool firstImport = importLexiconJsonl(
        lexiconSample, app.store->projectDirectory(app.folder),
        LexiconImportMode::Merge, &mixedChoices, summary, lexiconError);
    app.vocabulary->load();
    app.posStore->load();
    VocabEntry* niz = nullptr;
    VocabEntry* id9 = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      if (entry.text == "nız") niz = &entry;
      if (entry.text == "ıu-vurg") id9 = &entry;
    }
    if (niz) {
      lexiconNizId = niz->id;
      bool hasDefinition = false;
      for (const auto& meaning : niz->meanings) {
        if (meaning.find("人 者 person") != std::string::npos) hasDefinition = true;
      }
      const bool freshMerge = summary.added >= 5000 && summary.merged == 1 &&
                              summary.duplicates == 1;
      const bool repeatedMerge = summary.added == 0 && summary.merged >= 5000 &&
                                 summary.duplicates == 1;
      bool hasDefaultCode = std::find(niz->codes.begin(), niz->codes.end(), "nız") !=
                            niz->codes.end();
      bool hasPhonetic = std::find(niz->phonetics.begin(), niz->phonetics.end(), "nı z") !=
                         niz->phonetics.end();
      lexiconOk = firstImport && summary.invalid == 0 && (freshMerge || repeatedMerge) &&
                  app.posStore->entries.size() >= 15 && hasPhonetic && hasDefaultCode &&
                  !niz->posMeanings.empty() && hasDefinition;
      lexiconMergeOk = lexiconOk;
      lexiconPerwordOk = lexiconOk;
    }
    lexiconId9Ok = id9 && id9->type == "text" && id9->text == "ıu-vurg";
    std::string nizOriginalId = lexiconNizId;
    if (niz && summary.added >= 5000) {
      niz->codes = {"keep"};
      app.vocabulary->save();
      app.vocabulary->load();
    }
    if (firstImport) {
      std::map<std::string, LexiconDuplicateChoice> allMergeChoices = {
          {"e", LexiconDuplicateChoice::Merge},
          {"u", LexiconDuplicateChoice::Merge},
      };
      LexiconImportSummary mergeAllSummary;
      const bool mergeAllImport = importLexiconJsonl(
          lexiconSample, app.store->projectDirectory(app.folder),
          LexiconImportMode::Merge, &allMergeChoices, mergeAllSummary, lexiconError);
      const bool mergeAllOk = mergeAllImport && mergeAllSummary.added == 0 &&
                              mergeAllSummary.merged == 5314 &&
                              mergeAllSummary.duplicates == 0;
      std::map<std::string, LexiconDuplicateChoice> allKeepChoices = {
          {"e", LexiconDuplicateChoice::KeepFirst},
          {"u", LexiconDuplicateChoice::KeepFirst},
      };
      LexiconImportSummary duplicateSummary;
      const bool duplicateImport = importLexiconJsonl(
          lexiconSample, app.store->projectDirectory(app.folder),
          LexiconImportMode::Merge, &allKeepChoices,
          duplicateSummary, lexiconError);
      lexiconDuplicateOk = mergeAllOk && duplicateImport && duplicateSummary.added == 0 &&
                           duplicateSummary.duplicates == 2 &&
                           duplicateSummary.merged == 5312;
      const fs::path badLexicon = "/tmp/lexicon-bad.jsonl";
      {
        std::ofstream bad(badLexicon);
        bad << "{\"bad\":";
      }
      LexiconImportSummary badSummary;
      const bool badImport = importLexiconJsonl(
          badLexicon, app.store->projectDirectory(app.folder),
          LexiconImportMode::Skip, &allKeepChoices, badSummary, lexiconError);
      lexiconBadLineOk = badImport && badSummary.invalid == 1 && badSummary.added == 0;
      LexiconImportSummary overwriteSummary;
      const bool overwriteImport = importLexiconJsonl(
          lexiconSample, app.store->projectDirectory(app.folder),
          LexiconImportMode::Overwrite, &allKeepChoices,
          overwriteSummary, lexiconError);
      lexiconOverwriteOk = overwriteImport && overwriteSummary.added == 0 &&
                           overwriteSummary.updated >= 5000 &&
                           overwriteSummary.duplicates == 2;
      app.vocabulary->load();
      VocabEntry* nizAfter = nullptr;
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.text == "nız") nizAfter = const_cast<VocabEntry*>(&entry);
      }
      if (nizAfter) {
        bool keptCode = std::find(nizAfter->codes.begin(), nizAfter->codes.end(), "keep") !=
                        nizAfter->codes.end();
        lexiconOverwriteOk = lexiconOverwriteOk && keptCode &&
                             nizAfter->id == nizOriginalId &&
                             nizAfter->phonetic == "nı z" &&
                             nizAfter->phonetics.size() == 1;
      } else {
        lexiconOverwriteOk = false;
      }
      app.posStore->load();
    }
    app.vocabSearch[0] = '\0';
    app.screen = App::Screen::Vocabulary;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocab-import.png") && ok;
    std::snprintf(app.vocabSearch, sizeof(app.vocabSearch), "%s", "nız");
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocab-import-search.png") && ok;
    if (!lexiconNizId.empty()) {
      app.editVocabulary(lexiconNizId);
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-import-editor.png") && ok;
    }
    app.vocabSearch[0] = '\0';
    app.screen = App::Screen::Vocabulary;
  }
  if (app.vocabulary && app.posStore) {
    std::string unicodeId;
    std::vector<std::string> unicodeCodepoints = {"12ab", "34cd"};
    for (auto& entry : app.vocabulary->entries) {
      if (entry.type == "unicode" && entry.codepoints == unicodeCodepoints) {
        unicodeId = entry.id;
        entry.meanings = {"旧释义"};
        entry.phonetics = {"old"};
        entry.phonetic = "old";
        entry.codes = {"u12"};
        entry.updatedAt = 1794402000000;
        break;
      }
    }
    if (unicodeId.empty()) {
      VocabEntry created;
      created.id = Store::newUuid();
      created.type = "unicode";
      created.codepoints = unicodeCodepoints;
      created.meanings = {"旧释义"};
      created.phonetics = {"old"};
      created.phonetic = "old";
      created.codes = {"u12"};
      created.createdAt = created.updatedAt = 1794402000000;
      unicodeId = created.id;
      app.vocabulary->entries.push_back(created);
    }
    app.vocabulary->save();
    app.vocabulary->load();
    const std::string unicodeDisplay = codepointsToUtf8(unicodeCodepoints);
    const fs::path unicodeJsonl = "/tmp/lexicon-unicode.jsonl";
    {
      json line;
      line["rendered"] = unicodeDisplay;
      line["pronunciation"] = "uni-new";
      line["type"] = "n";
      line["definition"] = "新释义";
      std::ofstream out(unicodeJsonl);
      out << line.dump() << "\n";
    }
    LexiconImportSummary unicodeMerge;
    std::string unicodeError;
    std::map<std::string, LexiconDuplicateChoice> unicodeChoices;
    const bool unicodeMergeImport = importLexiconJsonl(
        unicodeJsonl, app.store->projectDirectory(app.folder),
        LexiconImportMode::Merge, &unicodeChoices,
        unicodeMerge, unicodeError);
    app.vocabulary->load();
    const VocabEntry* unicodeAfterMerge = nullptr;
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.id == unicodeId) unicodeAfterMerge = &entry;
    }
    bool unicodeMergeOk = unicodeMergeImport && unicodeMerge.added == 0 &&
                          unicodeMerge.merged == 1 && unicodeAfterMerge &&
                          unicodeAfterMerge->type == "unicode" &&
                          unicodeAfterMerge->codepoints == unicodeCodepoints &&
                          unicodeAfterMerge->id == unicodeId &&
                          std::find(unicodeAfterMerge->meanings.begin(),
                                    unicodeAfterMerge->meanings.end(), "旧释义") !=
                              unicodeAfterMerge->meanings.end() &&
                          std::find(unicodeAfterMerge->meanings.begin(),
                                    unicodeAfterMerge->meanings.end(), "新释义") !=
                              unicodeAfterMerge->meanings.end() &&
                          std::find(unicodeAfterMerge->phonetics.begin(),
                                    unicodeAfterMerge->phonetics.end(), "uni-new") !=
                              unicodeAfterMerge->phonetics.end();
    app.vocabSearch[0] = '\0';
    std::snprintf(app.vocabSearch, sizeof(app.vocabSearch), "%s", "u12");
    app.screen = App::Screen::Vocabulary;
    app.vocabPage = 1;
    app.vocabScrollTop = true;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocab-unicode-merge.png") && ok;
    LexiconImportSummary unicodeOverwrite;
    const bool unicodeOverwriteImport = importLexiconJsonl(
        unicodeJsonl, app.store->projectDirectory(app.folder),
        LexiconImportMode::Overwrite, &unicodeChoices,
        unicodeOverwrite, unicodeError);
    app.vocabulary->load();
    const VocabEntry* unicodeAfterOverwrite = nullptr;
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.id == unicodeId) unicodeAfterOverwrite = &entry;
    }
    bool unicodeOverwriteOk = unicodeOverwriteImport && unicodeOverwrite.added == 0 &&
                              unicodeOverwrite.updated == 1 && unicodeAfterOverwrite &&
                              unicodeAfterOverwrite->type == "unicode" &&
                              unicodeAfterOverwrite->codepoints == unicodeCodepoints &&
                              unicodeAfterOverwrite->id == unicodeId &&
                              unicodeAfterOverwrite->phonetics.size() == 1 &&
                              unicodeAfterOverwrite->phonetic == "uni-new" &&
                              unicodeAfterOverwrite->meanings.size() == 1 &&
                              unicodeAfterOverwrite->meanings[0] == "新释义" &&
                              std::find(unicodeAfterOverwrite->codes.begin(),
                                        unicodeAfterOverwrite->codes.end(),
                                        unicodeDisplay) != unicodeAfterOverwrite->codes.end();
    LexiconImportSummary unicodeSkip;
    const bool unicodeSkipImport = importLexiconJsonl(
        unicodeJsonl, app.store->projectDirectory(app.folder),
        LexiconImportMode::Skip, &unicodeChoices,
        unicodeSkip, unicodeError);
    lexiconUnicodeOk = unicodeMergeOk && unicodeOverwriteOk && unicodeSkipImport &&
                       unicodeSkip.duplicates == 1 && unicodeSkip.added == 0;
    app.vocabulary->load();
    app.vocabSearch[0] = '\0';
    app.screen = App::Screen::Vocabulary;
  }
  if (app.vocabulary) {
    VocabEntry* nizForMulti = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      if (entry.id == lexiconNizId) nizForMulti = &entry;
    }
    if (nizForMulti) {
      nizForMulti->phonetics = {"nı z", "ni z"};
      nizForMulti->phonetic = "nı z";
      app.vocabulary->save();
      app.vocabulary->load();
      app.editVocabulary(lexiconNizId);
      std::snprintf(app.vocabSearch, sizeof(app.vocabSearch), "%s", "nı z");
      app.screen = App::Screen::Vocabulary;
      app.vocabPage = 1;
      app.vocabScrollTop = true;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-multi-phonetic.png") && ok;
    }
    app.vocabSearch[0] = '\0';
    app.vocabPage = 1;
    app.screen = App::Screen::Vocabulary;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocab-merge.png") && ok;
    app.vocabPage = 2;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "vocab-page-slider.png") && ok;
    const VocabEntry* appleForPicker = nullptr;
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.text == "apple") appleForPicker = &entry;
    }
    if (appleForPicker) app.editVocabulary(appleForPicker->id);
    app.openPicker();
    std::vector<const VocabEntry*> pickerCandidates;
    if (app.vocabulary) {
      for (const auto& entry : app.vocabulary->entries) {
        if (entry.id != app.editEntry.id) pickerCandidates.push_back(&entry);
      }
    }
    if (pickerCandidates.size() >= 52) {
      app.pickerSelected.clear();
      app.pickerSelected.push_back(pickerCandidates[0]->id);
      app.pickerSelected.push_back(pickerCandidates[1]->id);
      app.pickerPage = 1;
      renderFrame(app);
      app.pickerSelected.push_back(pickerCandidates[50]->id);
      app.pickerPage = 2;
      renderFrame(app);
      pickerCrossPageOk = app.pickerSelected.size() == 3;
      app.editEntry.parts = app.pickerSelected;
      app.editDirty = true;
    }
    ok = saveScreenshot(app, outputDir / "vocab-picker-page.png") && ok;
    app.pickerOpen = false;
    app.vocabPage = 1;
  }
  if (app.vocabulary && app.selectedCourse()) {
    std::string firstId;
    std::string secondId;
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.text == "nız") firstId = entry.id;
      if (entry.text == "e") secondId = entry.id;
    }
    app.openQuestionEditor("");
    app.editQuestion.segments = {{"word", firstId, ""}, {"punct", "", "，"}};
    app.editQuestion.segments.push_back({"word", secondId, ""});
    app.editQuestion.segments.push_back({"punct", "", "。"});
    app.editQuestion.parts = {firstId, secondId};
    app.sentenceTokenItems.clear();
    {
      QuestionOptionItem a;
      a.kind = "vocab";
      a.vocabId = firstId;
      app.sentenceTokenItems.push_back(a);
      QuestionOptionItem comma;
      comma.kind = "text";
      comma.text = "，";
      app.sentenceTokenItems.push_back(comma);
      QuestionOptionItem b;
      b.kind = "vocab";
      b.vocabId = secondId;
      app.sentenceTokenItems.push_back(b);
      QuestionOptionItem period;
      period.kind = "text";
      period.text = "。";
      app.sentenceTokenItems.push_back(period);
    }
    if (Course* oldCourse = app.selectedCourse(); oldCourse && !oldCourse->questions.empty()) {
      oldCourse->questions[0].parts = {firstId};
      oldCourse->questions[0].segments.clear();
      oldCourse->questions[0].name = "旧词题";
      app.persist();
    }
    std::snprintf(app.questionOptions[0], sizeof(app.questionOptions[0]), "%s", "人 者 person");
    std::snprintf(app.questionOptions[1], sizeof(app.questionOptions[1]), "%s", "字母E");
    std::snprintf(app.questionOptions[2], sizeof(app.questionOptions[2]), "%s", "错误选项");
    std::snprintf(app.questionOptions[3], sizeof(app.questionOptions[3]), "%s", "另一个错误");
    app.questionCorrectIndex = 1;
    std::error_code audioEc;
    fs::path audioDir = app.currentProjectDirectory() / "resources" / "audio";
    fs::create_directories(audioDir, audioEc);
    fs::path questionAudio = audioDir / "question_smoke_audio.wav";
    std::vector<Uint8> silence(88200, 0);
    if (writeWavFile(questionAudio, silence, 44100, 1)) {
      app.editQuestion.audio = "resources/audio/question_smoke_audio.wav";
      app.editQuestion.audioDuration = 1000;
      app.editQuestion.audioStart = 200;
      app.editQuestion.audioEnd = 800;
      app.ensureAudioLoaded();
      if (app.audioStore) app.audioStore->registerFile(questionAudio);
    }
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "question-editor.png") && ok;
    ok = saveScreenshot(app, outputDir / "question-punctuation.png") && ok;
    ok = saveScreenshot(app, outputDir / "question-audio-trim.png") && ok;
    app.saveQuestion();
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "question-list.png") && ok;
    std::ifstream reloadInput(app.currentProjectDirectory() / "structure.json");
    json reloadJson;
    reloadInput >> reloadJson;
    std::string savedQuestionId;
    bool savedQuestionOk = false;
    bool oldCompatible = false;
    for (const auto& chapter : reloadJson.value("chapters", json::array())) {
      for (const auto& unit : chapter.value("units", json::array())) {
        for (const auto& course : unit.value("courses", json::array())) {
          for (const auto& question : course.value("questions", json::array())) {
            const auto partsValue = question.value("parts", json::array());
            const auto optionsValue = question.value("options", json::array());
            const auto segmentsValue = question.value("segments", json::array());
            if (!segmentsValue.empty()) {
              savedQuestionOk = partsValue.size() == 2 && segmentsValue.size() == 4 &&
                                optionsValue.size() == 4 &&
                                question.value("correctIndex", -1) == 1 &&
                                question.value("audioStart", -1) == 200 &&
                                question.value("audioEnd", -1) == 800 &&
                                !question.value("audio", "").empty();
              savedQuestionId = question.value("id", "");
            } else if (partsValue.size() == 1 && question.value("segments", json::array()).empty()) {
              oldCompatible = true;
            } else if (!question.value("name", "").empty()) {
              oldCompatible = true;
            }
          }
        }
      }
    }
    questionOk = savedQuestionOk && oldCompatible;
    learningOk = savedQuestionOk;
    if (!savedQuestionId.empty()) app.openQuestionEditor(savedQuestionId);
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "question-editor-reopen.png") && ok;
    app.screen = App::Screen::Audios;
    renderFrame(app);
    ok = saveScreenshot(app, outputDir / "audio-question-ref.png") && ok;
    app.screen = App::Screen::Course;
  }
  // ---- TTS: listen fallback, audio priority, vocabulary phonetic audio, migration ----
  bool ttsEngineOk = false;
  bool ttsSynthOk = false;
  bool ttsListenEditorOk = false;
  bool ttsListenFallbackOk = false;
  bool ttsAudioPriorityOk = false;
  bool ttsVocabOk = false;
  bool ttsMigrationOk = false;
  std::string ttsListenText;
  std::string ttsListenLang;
  std::string ttsListenGeneratedFile;
  int ttsListenGeneratedDuration = 0;
  std::string ttsVocabAudio;
  long long ttsVocabDuration = 0;
  std::string ttsMigratedText;
  std::string ttsMigratedLang;
  {
    const TtsEngineInfo engineInfo = detectTtsEngine();
    ttsEngineOk = engineInfo.available;
    TtsSynthesisResult probe = synthesizeTts("et", "en-US", 0.85,
                                              outputDir / "tts-probe.wav");
    ttsSynthOk = probe.ok && probe.durationMs > 100 && fs::exists(probe.file);
    std::fprintf(stderr, "FORGE_SMOKE tts engine=%s available=%d synth=%d duration=%d\n",
                 engineInfo.engine.c_str(), ttsEngineOk ? 1 : 0, ttsSynthOk ? 1 : 0,
                 probe.durationMs);
  }
  if (Course* ttsCourse = app.selectedCourse()) {
    Question* existingListen = nullptr;
    for (auto& question : ttsCourse->questions) {
      if (question.type == "listen" && question.tts == "et") existingListen = &question;
    }
    app.openQuestionEditor(existingListen ? existingListen->id : "");
    app.editQuestion.type = "listen";
    std::snprintf(app.arrangePromptInput, sizeof(app.arrangePromptInput), "%s",
                  "听到的词是什么意思？");
    std::snprintf(app.ttsTextInput, sizeof(app.ttsTextInput), "%s", "et");
    std::snprintf(app.ttsLangInput, sizeof(app.ttsLangInput), "%s", "en-US");
    app.editQuestion.audio.clear();
    app.editQuestion.audioDuration = 0;
    app.editQuestion.audioStart = 0;
    app.editQuestion.audioEnd = 0;
    app.questionCorrectIndex = 0;
    std::snprintf(app.questionOptions[0], sizeof(app.questionOptions[0]), "%s", "你好");
    std::snprintf(app.questionOptions[1], sizeof(app.questionOptions[1]), "%s", "狗");
    std::snprintf(app.questionOptions[2], sizeof(app.questionOptions[2]), "%s", "谢谢");
    std::snprintf(app.questionOptions[3], sizeof(app.questionOptions[3]), "%s", "是");
    app.saveQuestion();
    Question* listenQuestion = nullptr;
    for (auto& question : ttsCourse->questions) {
      if (question.type == "listen" && question.tts == "et") listenQuestion = &question;
    }
    if (listenQuestion) {
      const std::string listenId = listenQuestion->id;
      app.openQuestionEditor(listenId);
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "tts-listen-editor.png") && ok;
      ttsListenEditorOk = std::string(app.ttsTextInput) == "et" &&
                          std::string(app.ttsLangInput) == "en-US" &&
                          app.editQuestion.audio.empty();
      std::ifstream ttsJsonInput(app.currentProjectDirectory() / "structure.json");
      json ttsJson;
      ttsJsonInput >> ttsJson;
      bool jsonListenOk = false;
      for (const auto& chapter : ttsJson.value("chapters", json::array())) {
        for (const auto& unit : chapter.value("units", json::array())) {
          for (const auto& courseValue : unit.value("courses", json::array())) {
            for (const auto& questionValue : courseValue.value("questions", json::array())) {
              if (questionValue.value("type", "") == "listen" &&
                  questionValue.value("tts", "") == "et") {
                jsonListenOk = questionValue.value("ttsLang", "") == "en-US" &&
                               questionValue.value("audio", "").empty();
              }
            }
          }
        }
      }
      ttsListenEditorOk = ttsListenEditorOk && jsonListenOk;

      app.screen = App::Screen::Learning;
      app.learningCourseId = ttsCourse->id;
      app.learningQuestionId = listenId;
      app.listenAutoId.clear();
      app.learningAnswered = false;
      app.learningSelected = -1;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "tts-listen-learn.png") && ok;
      App::ListenPlayResult result = app.playListenAudio(*listenQuestion);
      ttsListenText = result.text;
      ttsListenLang = result.lang;
      ttsListenGeneratedFile = result.file;
      ttsListenGeneratedDuration = result.file.empty() ? 0 : wavDurationMs(pathFromUtf8(result.file));
      ttsListenFallbackOk = result.usedTts && result.synthesized && result.text == "et" &&
                            result.lang == "en-US" && !result.file.empty() &&
                            fs::exists(pathFromUtf8(result.file)) &&
                            ttsListenGeneratedDuration > 100;
      if (ttsListenFallbackOk) {
        std::error_code copyEc;
        fs::copy_file(pathFromUtf8(result.file), outputDir / "tts-listen.wav",
                      fs::copy_options::overwrite_existing, copyEc);
      }
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "tts-listen-playing.png") && ok;

      const std::string originalAudio = listenQuestion->audio;
      const long long originalDuration = listenQuestion->audioDuration;
      const long long originalStart = listenQuestion->audioStart;
      const long long originalEnd = listenQuestion->audioEnd;
      listenQuestion->audio = "resources/audio/question_smoke_audio.wav";
      listenQuestion->audioDuration = 1000;
      listenQuestion->audioStart = 200;
      listenQuestion->audioEnd = 800;
      App::ListenPlayResult priority = app.playListenAudio(*listenQuestion);
      ttsAudioPriorityOk = !priority.usedTts &&
                           app.playingAudioFile == "resources/audio/question_smoke_audio.wav";
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "tts-audio-priority.png") && ok;
      listenQuestion->audio = originalAudio;
      listenQuestion->audioDuration = originalDuration;
      listenQuestion->audioStart = originalStart;
      listenQuestion->audioEnd = originalEnd;
      app.persist();
      app.stopAudioPlayback();
      app.screen = App::Screen::Course;
    }
  }

  if (app.vocabulary) {
    VocabEntry* ttsVocabEntry = nullptr;
    for (auto& entry : app.vocabulary->entries) {
      if (entry.text == "banana") ttsVocabEntry = &entry;
    }
    if (ttsVocabEntry) {
      const std::string ttsVocabId = ttsVocabEntry->id;
      app.editVocabulary(ttsVocabId);
      app.focusAudioSection = true;
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-tts-editor.png") && ok;
      const std::string ttsText = app.ttsPhoneticText(app.editEntry);
      const std::string ttsLang = app.projectTtsLang();
      app.playTtsText(ttsText, ttsLang);
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-tts-preview.png") && ok;
      const bool previewSynthesized =
          !ttsText.empty() && fs::exists(app.ttsCachePath(ttsText, ttsLang));
      const bool generated = app.generateTtsExampleAudio();
      renderFrame(app);
      ok = saveScreenshot(app, outputDir / "vocab-tts-generated.png") && ok;
      const bool pendingOk = generated && !app.editEntry.audio.empty() &&
                             fs::exists(app.audioAbsolute(app.editEntry.audio)) &&
                             app.editEntry.audioDuration > 100;
      if (generated) {
        app.saveEditedVocabulary();
        app.loadVocabularyData();
        VocabEntry* saved = app.vocabulary ? app.vocabulary->find(ttsVocabId) : nullptr;
        if (saved) {
          ttsVocabAudio = saved->audio;
          ttsVocabDuration = static_cast<long long>(saved->audioDuration);
          app.editVocabulary(ttsVocabId);
          app.focusAudioSection = true;
          renderFrame(app);
          ok = saveScreenshot(app, outputDir / "vocab-tts-reopen.png") && ok;
          const bool reopenOk = !saved->audio.empty() && saved->audioDuration > 100 &&
                                fs::exists(app.audioAbsolute(saved->audio)) &&
                                app.editEntry.audio == saved->audio;
          ttsVocabOk = previewSynthesized && pendingOk && reopenOk;
        }
      }
      app.focusAudioSection = false;
      app.screen = App::Screen::Vocabulary;
    }
  }

  {
    std::vector<fs::path> conlangCandidates;
    if (const char* externalDir = std::getenv("FORGE_MIGRATION_OUT")) {
      conlangCandidates.push_back(fs::path(externalDir) / "Nortu-Intro-html.conlang");
    }
    conlangCandidates.push_back(fs::path("/ai/nortu") /
                                 "Nortu-Intro-html.conlang");
    conlangCandidates.push_back(fs::path("migration") / "Nortu-Intro-html.conlang");
    conlangCandidates.push_back(fs::path("..") / "migration" / "Nortu-Intro-html.conlang");
    conlangCandidates.push_back(fs::current_path() / "migration" / "Nortu-Intro-html.conlang");
    fs::path conlang;
    for (const auto& candidate : conlangCandidates) {
      if (fs::exists(candidate)) { conlang = candidate; break; }
    }
    ProjectSummary migrated;
    std::string migrateError;
    if (!conlang.empty() && app.store->importConlang(conlang, migrated, migrateError)) {
      ProjectSummary migratedProject;
      Structure migratedStructure;
      app.store->loadProject(migrated.folder, migratedProject, migratedStructure);
      int questionCount = 0;
      Question* migratedListen = nullptr;
      for (auto& chapter : migratedStructure.chapters) {
        for (auto& unit : chapter.units) {
          for (auto& course : unit.courses) {
            for (auto& question : course.questions) {
              ++questionCount;
              if (question.type == "listen" && question.tts == "et") migratedListen = &question;
            }
          }
        }
      }
      const bool migratedDataOk = migratedProject.ttsLang == "en-US" && questionCount == 10 &&
                                  migratedListen != nullptr &&
                                  migratedListen->ttsLang == "en-US";
      if (migratedDataOk && migratedListen) {
        ttsMigratedText = migratedListen->tts;
        ttsMigratedLang = migratedListen->ttsLang;
        // Prove the migrated listen card uses TTS when its generated audio is
        // temporarily unavailable, then restore the file and keep audio priority.
        const std::string savedFolder = app.folder;
        ProjectSummary savedProject = app.project;
        Structure savedStructure = app.structure;
        const std::string savedChapter = app.chapterId;
        const std::string savedUnit = app.unitId;
        const std::string savedCourse = app.courseId;
        const std::string savedLearningCourse = app.learningCourseId;
        const std::string savedLearningQuestion = app.learningQuestionId;
        app.folder = migrated.folder;
        app.project = migratedProject;
        app.structure = migratedStructure;
        app.chapterId = app.structure.chapters.empty() ? "" : app.structure.chapters[0].id;
        app.unitId = app.structure.chapters.empty() || app.structure.chapters[0].units.empty()
                         ? "" : app.structure.chapters[0].units[0].id;
        app.courseId = app.structure.chapters.empty() || app.structure.chapters[0].units.empty() ||
                               app.structure.chapters[0].units[0].courses.empty()
                           ? "" : app.structure.chapters[0].units[0].courses[0].id;
        if (Course* migratedCourse = app.selectedCourse()) {
          Question* listen = nullptr;
          for (auto& question : migratedCourse->questions) {
            if (question.type == "listen" && question.tts == "et") listen = &question;
          }
          if (listen) {
            const std::string audio = listen->audio;
            const long long duration = listen->audioDuration;
            const long long start = listen->audioStart;
            const long long end = listen->audioEnd;
            listen->audio.clear();
            listen->audioDuration = 0;
            listen->audioStart = 0;
            listen->audioEnd = 0;
            app.screen = App::Screen::Learning;
            app.learningCourseId = migratedCourse->id;
            app.learningQuestionId = listen->id;
            app.listenAutoId.clear();
            app.learningAnswered = false;
            app.learningSelected = -1;
            renderFrame(app);
            ok = saveScreenshot(app, outputDir / "tts-migration-learn.png") && ok;
            App::ListenPlayResult result = app.playListenAudio(*listen);
            ttsMigrationOk = migratedDataOk && result.usedTts && result.synthesized &&
                             result.text == "et" && result.lang == "en-US" &&
                             fs::exists(pathFromUtf8(result.file));
            if (ttsMigrationOk) {
              std::error_code copyEc;
              fs::copy_file(pathFromUtf8(result.file), outputDir / "tts-migration.wav",
                            fs::copy_options::overwrite_existing, copyEc);
            }
            listen->audio = audio;
            listen->audioDuration = duration;
            listen->audioStart = start;
            listen->audioEnd = end;
            App::ListenPlayResult restored = app.playListenAudio(*listen);
            ttsMigrationOk = ttsMigrationOk && !restored.usedTts;
            app.stopAudioPlayback();
          }
        }
        app.folder = savedFolder;
        app.project = savedProject;
        app.structure = savedStructure;
        app.chapterId = savedChapter;
        app.unitId = savedUnit;
        app.courseId = savedCourse;
        app.learningCourseId = savedLearningCourse;
        app.learningQuestionId = savedLearningQuestion;
        app.screen = App::Screen::Course;
      }
      app.store->deleteProject(migrated.folder);
      std::fprintf(stderr,
                   "FORGE_SMOKE tts_migration data=%d tts=%d text=%s lang=%s err=%s\n",
                   migratedDataOk ? 1 : 0, ttsMigrationOk ? 1 : 0,
                   ttsMigratedText.c_str(), ttsMigratedLang.c_str(), migrateError.c_str());
    } else {
      std::fprintf(stderr, "FORGE_SMOKE tts_migration import_failed path=%s err=%s\n",
                   conlang.string().c_str(), migrateError.c_str());
    }
  }

  {
    std::ofstream evidence(outputDir / "tts-evidence.json");
    json value;
    value["engine"] = detectTtsEngine().engine;
    value["engine_available"] = ttsEngineOk;
    value["probe_duration_ms"] = ttsSynthOk ? wavDurationMs(outputDir / "tts-probe.wav") : 0;
    value["listen_editor"] = ttsListenEditorOk;
    value["listen_fallback"] = ttsListenFallbackOk;
    value["listen_text"] = ttsListenText;
    value["listen_lang"] = ttsListenLang;
    value["listen_audio_file"] = ttsListenGeneratedFile;
    value["listen_audio_duration_ms"] = ttsListenGeneratedDuration;
    value["audio_priority"] = ttsAudioPriorityOk;
    value["vocab_tts"] = ttsVocabOk;
    value["vocab_audio"] = ttsVocabAudio;
    value["vocab_audio_duration_ms"] = ttsVocabDuration;
    value["migration_tts"] = ttsMigrationOk;
    value["migration_text"] = ttsMigratedText;
    value["migration_lang"] = ttsMigratedLang;
    evidence << value.dump(2) << std::endl;
  }

  const fs::path exportPath = outputDir / "export.conlang";
  std::string error;
  {
    std::ofstream stats(app.store->projectDirectory(app.folder) / "learning-stats.json");
    stats << R"({"version":1,"courses":{"smoke":{"bestCorrect":1,"bestTotal":2,"bestAccuracy":50,"updatedAt":1}}})";
  }
  const bool exported = app.store->exportProject(app.folder, exportPath, error);
  const bool learningStatsExcluded = exported &&
      !zipContainsPrefix(exportPath, "learning-stats.json");
  const bool zipOk = exported && zipContains(exportPath, {"project.json", "structure.json",
                                                          "vocabulary.json", "fonts.json",
                                                          "images.json", "audios.json",
                                                          "pos.json"}) &&
                     learningStatsExcluded &&
                     zipContainsPrefix(exportPath, "resources/images/") &&
                     zipContainsPrefix(exportPath, "resources/audio/") &&
                     zipContainsPrefix(exportPath, "resources/courses/");
  ProjectSummary imported;
  bool importedOk = app.store->importConlang(exportPath, imported, error);
  const bool learningStatsImportExcluded = importedOk &&
      !fs::exists(app.store->projectDirectory(imported.folder) / "learning-stats.json");
  bool importStatsOk = importedOk && learningStatsImportExcluded &&
                       imported.stats.chapters == 1 &&
                       imported.stats.courses == 1 && imported.stats.questions >= 3;
  if (importedOk) {
    VocabularyStore importedVocab(app.store->projectDirectory(imported.folder));
    FontStore importedFonts(app.store->projectDirectory(imported.folder));
    ImageStore importedImages(app.store->projectDirectory(imported.folder));
    AudioStore importedAudios(app.store->projectDirectory(imported.folder));
    PosStore importedPos(app.store->projectDirectory(imported.folder));
    bool importedPosMeanings = false;
    bool importedPhonetic = false;
    for (const auto& entry : importedVocab.entries) {
      if (entry.text == "banana" && entry.posMeanings.size() == 2 &&
          entry.meanings.size() == 2) {
        importedPosMeanings = true;
      }
      if (entry.text == "banana" && entry.phonetic == "/ˈæp.əl/") importedPhonetic = true;
    }
    importStatsOk = importStatsOk && importedVocab.entries.size() >= 4 &&
                    !importedFonts.fonts.empty() && !importedImages.images.empty() &&
                    !importedAudios.audios.empty() && importedPos.entries.size() >= 2 &&
                    importedPosMeanings && importedPhonetic;
    app.store->deleteProject(imported.folder);
  }

  const fs::path badZip = outputDir / "bad.conlang";
  {
    std::ofstream bad(badZip, std::ios::binary);
    bad << "not a zip";
  }
  ProjectSummary invalid;
  std::string invalidError;
  const std::size_t beforeInvalid = app.store->listProjects().size();
  const bool invalidRejected = !app.store->importConlang(badZip, invalid, invalidError);
  const bool noResidue = app.store->listProjects().size() == beforeInvalid;

  const bool pinBefore = app.projects.front().pinned;
  app.store->togglePin(app.folder);
  app.refreshProjects();
  bool pinToggled = false;
  for (const auto& project : app.projects) {
    if (project.folder == app.folder) pinToggled = project.pinned != pinBefore;
  }
  app.store->togglePin(app.folder);
  app.refreshProjects();

  ProjectSummary temp = app.store->createProject("临时删除项目", "");
  bool deleted = !temp.folder.empty() && app.store->deleteProject(temp.folder);
  const bool noTemp = app.store->listProjects().size() == beforeInvalid;

  ProjectSummary persisted;
  Structure persistedStructure;
  const bool persistence = app.store->loadProject(app.folder, persisted, persistedStructure);
  VocabularyStore persistedVocab(app.store->projectDirectory(app.folder));
  FontStore persistedFonts(app.store->projectDirectory(app.folder));
  const bool dataOk = persistence && persistedStructure.chapters.size() == 1 &&
                      persistedStructure.chapters[0].units.size() == 1 &&
                      persistedStructure.chapters[0].units[0].courses.size() == 1 &&
                      persistedStructure.chapters[0].units[0].courses[0].questions.size() >= 3 &&
                      persistedVocab.entries.size() >= 3 && !persistedFonts.fonts.empty();

  const fs::path browserExportPath = outputDir / "browser-export.conlang";
  app.browserOpen = true;
  app.browserMode = App::BrowserMode::ExportConlang;
  app.browserDir = outputDir;
  std::snprintf(app.browserFileInput, sizeof(app.browserFileInput), "%s",
                "browser-export.conlang");
  app.applyBrowser();
  const bool browserExported = fs::exists(browserExportPath) &&
                               zipContains(browserExportPath, {"project.json", "structure.json",
                                                               "vocabulary.json", "fonts.json"});
  app.browserOpen = true;
  app.browserMode = App::BrowserMode::ImportConlang;
  app.browserDir = outputDir;
  std::snprintf(app.browserFileInput, sizeof(app.browserFileInput), "%s",
                "browser-export.conlang");
  const std::size_t browserCountBefore = app.store->listProjects().size();
  app.applyBrowser();
  ProjectSummary browserImported;
  bool browserImportedOk = false;
  for (const auto& project : app.store->listProjects()) {
    if (project.name == "桌面测试" && project.folder != app.folder) {
      browserImportedOk = true;
      browserImported = project;
      break;
    }
  }
  if (!browserImported.folder.empty()) app.store->deleteProject(browserImported.folder);
  const bool browserImportKept = app.store->listProjects().size() == browserCountBefore;

  std::ofstream report(outputDir / "smoke-report.txt");
  report << "SMOKE " << (ok && exported && zipOk && importedOk && importStatsOk &&
                          invalidRejected && noResidue && pinToggled && deleted && noTemp && dataOk &&
                          browserExported && browserImportedOk && browserImportKept &&
                          vocabOk && fontOk && invalidFontRejected && invalidFontNoResidue &&
                          imagesOk && imageRefOk && referencedDeleteBlocked && unusedDeleted &&
                          cropOk && drawOk && invalidImageRejected && invalidImageNoResidue &&
                          pendingCleanup && audioOk && audioRefOk && audioDeleteBlocked &&
                          unusedAudioDeleted && audioTrimOk && audioRecordGraceful &&
                          invalidAudioRejected && invalidAudioNoResidue &&
                          audioPendingCleanup && unregisteredAudioListed && audioVocabSave &&
                          posOk && posDeleteOk && posMeaningsOk && oldVocabCompat &&
                          emptyGroupBlocked && posDeleteUnknown && phoneticOk && oldPhoneticCompat &&
                          lexiconOk && lexiconMergeOk && lexiconDuplicateOk &&
                          lexiconBadLineOk && lexiconId9Ok && lexiconOverwriteOk &&
                          pickerCrossPageOk && lexiconPromptOk && lexiconUnicodeOk &&
                          questionOk && ttsEngineOk && ttsSynthOk && ttsListenEditorOk &&
                          ttsListenFallbackOk && ttsAudioPriorityOk && ttsVocabOk &&
                          ttsMigrationOk
                              ? "PASS" : "FAIL") << std::endl;
  report << "created=" << (created ? "true" : "false") << "\n";
  report << "folder=" << app.folder << "\n";
  report << "project=" << persisted.name << "\n";
  report << "chapters=" << persistedStructure.chapters.size()
         << " units=" << (persistedStructure.chapters.empty() ? 0 : persistedStructure.chapters[0].units.size())
         << " courses=" << (persistedStructure.chapters.empty() || persistedStructure.chapters[0].units.empty()
                                ? 0 : persistedStructure.chapters[0].units[0].courses.size())
         << " questions=" << (persistedStructure.chapters.empty() || persistedStructure.chapters[0].units.empty() ||
                                     persistedStructure.chapters[0].units[0].courses.empty()
                                 ? 0 : persistedStructure.chapters[0].units[0].courses[0].questions.size())
         << "\n";
  report << "vocabulary=" << persistedVocab.entries.size() << "\n";
  report << "fonts=" << persistedFonts.fonts.size() << " active=" << persistedFonts.active << "\n";
  report << "unicode=" << (persistedVocab.entries.size() > 1
                               ? codepointsToUtf8(persistedVocab.entries[1].codepoints) : "") << "\n";
  report << "zip=" << (zipOk ? "ok" : "bad") << "\n";
  report << "learning_stats_export=" << (learningStatsExcluded ? "excluded" : "included")
         << " import=" << (learningStatsImportExcluded ? "excluded" : "included") << "\n";
  report << "import=" << (importedOk && importStatsOk ? "ok" : "bad") << "\n";
  report << "invalid_rejected=" << (invalidRejected ? "true" : "false") << "\n";
  report << "pin_toggled=" << (pinToggled ? "true" : "false") << "\n";
  report << "delete_temp=" << (deleted ? "true" : "false") << "\n";
  report << "data=" << (dataOk ? "ok" : "bad") << "\n";
  report << "screenshots=" << (ok ? "ok" : "bad") << "\n";
  report << "browser_export=" << (browserExported ? "ok" : "bad") << "\n";
  report << "browser_import=" << (browserImportedOk ? "ok" : "bad") << "\n";
  report << "vocab_smoke=" << (vocabOk ? "ok" : "bad") << " font_smoke=" << (fontOk ? "ok" : "bad") << "\n";
  report << "invalid_font_rejected=" << (invalidFontRejected ? "true" : "false") << "\n";
  report << "invalid_font_no_residue=" << (invalidFontNoResidue ? "true" : "false") << "\n";
  report << "images=" << (app.imageStore ? app.imageStore->images.size() : 0) << std::endl;
  report << "image_ref=" << (imageRefOk ? "true" : "false")
         << " referenced_delete_blocked=" << (referencedDeleteBlocked ? "true" : "false")
         << " unused_deleted=" << (unusedDeleted ? "true" : "false") << std::endl;
  report << "crop=" << (cropOk ? "true" : "false")
         << " draw=" << (drawOk ? "true" : "false")
         << " pending_cleanup=" << (pendingCleanup ? "true" : "false") << std::endl;
  report << "invalid_image_rejected=" << (invalidImageRejected ? "true" : "false")
         << " invalid_image_no_residue=" << (invalidImageNoResidue ? "true" : "false") << std::endl;
  report << "unregistered_listed=" << (unregisteredListed ? "true" : "false")
         << " image_vocab_save=" << (imageVocabSave ? "true" : "false") << std::endl;
  report << "audios=" << (app.audioStore ? app.audioStore->audios.size() : 0)
         << " audio_ref=" << (audioRefOk ? "true" : "false")
         << " audio_delete_blocked=" << (audioDeleteBlocked ? "true" : "false")
         << " unused_audio_deleted=" << (unusedAudioDeleted ? "true" : "false") << std::endl;
  report << "audio_trim=" << (audioTrimOk ? "true" : "false")
         << " audio_record_graceful=" << (audioRecordGraceful ? "true" : "false")
         << " audio_pending_cleanup=" << (audioPendingCleanup ? "true" : "false") << std::endl;
  report << "invalid_audio_rejected=" << (invalidAudioRejected ? "true" : "false")
         << " invalid_audio_no_residue=" << (invalidAudioNoResidue ? "true" : "false")
         << " unregistered_audio=" << (unregisteredAudioListed ? "true" : "false")
         << " audio_vocab_save=" << (audioVocabSave ? "true" : "false") << std::endl;
  report << "pos=" << (app.posStore ? app.posStore->entries.size() : 0)
         << " pos_ok=" << (posOk ? "true" : "false")
         << " pos_delete=" << (posDeleteOk ? "true" : "false")
         << " pos_meanings=" << (posMeaningsOk ? "true" : "false")
         << " old_vocab_compat=" << (oldVocabCompat ? "true" : "false")
         << " empty_group_blocked=" << (emptyGroupBlocked ? "true" : "false")
         << " pos_delete_unknown=" << (posDeleteUnknown ? "true" : "false")
         << " phonetic=" << (phoneticOk ? "true" : "false")
         << " old_phonetic_compat=" << (oldPhoneticCompat ? "true" : "false")
         << " lexicon=" << (lexiconOk ? "true" : "false")
         << " lexicon_duplicate=" << (lexiconDuplicateOk ? "true" : "false")
         << " lexicon_bad=" << (lexiconBadLineOk ? "true" : "false")
         << " lexicon_id9=" << (lexiconId9Ok ? "true" : "false")
         << " lexicon_overwrite=" << (lexiconOverwriteOk ? "true" : "false")
         << " lexicon_merge=" << (lexiconMergeOk ? "true" : "false")
         << " picker_cross_page=" << (pickerCrossPageOk ? "true" : "false")
         << " lexicon_prompt=" << (lexiconPromptOk ? "true" : "false")
         << " lexicon_perword=" << (lexiconPerwordOk ? "true" : "false")
         << " lexicon_unicode=" << (lexiconUnicodeOk ? "true" : "false")
         << " question=" << (questionOk ? "true" : "false")
         << " learning=" << (learningOk ? "true" : "false")
         << " tts_engine=" << (ttsEngineOk ? "true" : "false")
         << " tts_synth=" << (ttsSynthOk ? "true" : "false")
         << " tts_editor=" << (ttsListenEditorOk ? "true" : "false")
         << " tts_listen=" << (ttsListenFallbackOk ? "true" : "false")
         << " tts_audio_priority=" << (ttsAudioPriorityOk ? "true" : "false")
         << " tts_vocab=" << (ttsVocabOk ? "true" : "false")
         << " tts_migration=" << (ttsMigrationOk ? "true" : "false") << std::endl;
  report.close();
  SDL_Log("smoke report: %s", utf8(outputDir / "smoke-report.txt").c_str());
  const bool pass = ok && exported && zipOk && importedOk && importStatsOk && invalidRejected &&
                    noResidue && pinToggled && deleted && noTemp && dataOk &&
                    browserExported && browserImportedOk && browserImportKept && vocabOk && fontOk &&
                    invalidFontRejected && invalidFontNoResidue && imagesOk && imageRefOk &&
                    referencedDeleteBlocked && unusedDeleted && cropOk && drawOk &&
                    invalidImageRejected && invalidImageNoResidue && pendingCleanup &&
                    unregisteredListed && imageVocabSave && audioOk && audioRefOk &&
                    audioDeleteBlocked && unusedAudioDeleted && audioTrimOk &&
                    audioRecordGraceful && invalidAudioRejected && invalidAudioNoResidue &&
                    audioPendingCleanup && unregisteredAudioListed && audioVocabSave &&
                    posOk && posDeleteOk && questionOk && learningOk && lexiconPromptOk &&
                    lexiconPerwordOk && lexiconUnicodeOk && ttsEngineOk && ttsSynthOk &&
                    ttsListenEditorOk && ttsListenFallbackOk && ttsAudioPriorityOk &&
                    ttsVocabOk && ttsMigrationOk;
  SDL_Log("SMOKE %s", pass ? "PASS" : "FAIL");
  return pass ? 0 : 2;
}

void handleEvents(App& app) {
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    ImGui_ImplSDL2_ProcessEvent(&event);
    if (event.type == SDL_QUIT) app.running = false;
    if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE &&
        event.window.windowID == SDL_GetWindowID(app.window)) {
      app.running = false;
    }
  }
}

void renderVocabularyEditor(App& app) {
  if (ImGui::Button("← 词汇", ImVec2(100, 30))) app.backFromEditor();
  ImGui::SameLine();
  ImGui::TextDisabled("%s / %s", app.project.name.c_str(),
                      app.editIsNew ? "新建词汇" : "编辑词汇");
  ImGui::Spacing();
  pageTitle("EDIT VOCABULARY", app.editIsNew ? "新建词汇" : "编辑词汇",
            "显式保存；释义/编码/类型/内容写入 vocabulary.json。");
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 180;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("保存词汇", ImVec2(140, 34))) app.saveEditedVocabulary();
  ImGui::Spacing();

  ImGui::TextDisabled("类型");
  const char* types[] = {"文本词语", "Unicode 编码词语", "自定义文字组合词", "自定义文字"};
  const char* typeIds[] = {"text", "unicode", "combo", "image"};
  for (int i = 0; i < 4; ++i) {
    if (ImGui::RadioButton(types[i], app.editEntry.type == typeIds[i])) {
      app.editEntry.type = typeIds[i];
      app.editDirty = true;
    }
    if (i < 3) ImGui::SameLine();
  }
  ImGui::Separator();

  ImGui::TextUnformatted("词性（可多选）");
  app.ensurePosLoaded();
  if (!app.posStore || app.posStore->entries.empty()) {
    ImGui::TextDisabled("请先在资源管理→词性管理创建词性");
  } else {
    int column = 0;
    for (const auto& pos : app.posStore->entries) {
      if (column == 1) ImGui::SameLine();
      ImGui::PushID(pos.id.c_str());
      bool checked = app.findPosMeaning(pos.id) != nullptr;
      const std::string label = pos.code.empty() ? pos.name : pos.name + " · " + pos.code;
      if (ImGui::Checkbox(label.c_str(), &checked)) app.togglePosMeaning(pos.id, checked);
      ImGui::PopID();
      column = (column + 1) % 2;
      if (column == 0) ImGui::Spacing();
    }
  }
  ImGui::Spacing();
  if (app.editEntry.posMeanings.empty()) {
    ImGui::TextUnformatted("释义（通用）");
    for (std::size_t i = 0; i < app.editEntry.meanings.size(); ++i) {
      ImGui::PushID(9000 + static_cast<int>(i));
      ImGui::SetNextItemWidth(-80);
      if (inputString("##meaning", app.editEntry.meanings[i])) app.editDirty = true;
      ImGui::SameLine();
      if (ImGui::Button("删除", ImVec2(60, 28))) {
        if (app.editEntry.meanings.size() > 1) {
          app.editEntry.meanings.erase(app.editEntry.meanings.begin() + i);
          app.editDirty = true;
        } else app.showToast("至少保留一条释义");
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 添加释义", ImVec2(120, 28))) {
      app.editEntry.meanings.push_back("");
      app.editDirty = true;
    }
  } else {
    for (const auto& pos : app.posStore->entries) {
      PosMeaning* group = app.findPosMeaning(pos.id);
      if (!group) continue;
      ImGui::PushID(pos.id.c_str());
      ImGui::TextUnformatted((pos.name + (pos.code.empty() ? "" : " [" + pos.code + "]")).c_str());
      ImGui::SameLine();
      if (ImGui::Button("取消选择", ImVec2(90, 26))) {
        app.togglePosMeaning(pos.id, false);
        ImGui::PopID();
        continue;
      }
      if (group->meanings.empty()) group->meanings.push_back("");
      for (std::size_t i = 0; i < group->meanings.size(); ++i) {
        ImGui::PushID(static_cast<int>(i) + 5000);
        ImGui::SetNextItemWidth(-80);
        if (inputString("##pos_meaning", group->meanings[i])) app.editDirty = true;
        ImGui::SameLine();
        if (ImGui::Button("删除", ImVec2(60, 28))) {
          if (group->meanings.size() > 1) {
            group->meanings.erase(group->meanings.begin() + i);
            app.editDirty = true;
          } else app.showToast("每个词性至少保留一条释义");
        }
        ImGui::PopID();
      }
      if (ImGui::Button("＋ 添加该词性释义", ImVec2(150, 28))) {
        group->meanings.push_back("");
        app.editDirty = true;
      }
      ImGui::PopID();
      ImGui::Spacing();
    }
  }

  ImGui::TextUnformatted("编码");
  for (std::size_t i = 0; i < app.editEntry.codes.size(); ++i) {
    ImGui::PushID(8000 + static_cast<int>(i));
    ImGui::SetNextItemWidth(-80);
    if (inputString("##code", app.editEntry.codes[i])) app.editDirty = true;
    ImGui::SameLine();
    if (ImGui::Button("删除", ImVec2(60, 28))) {
      if (app.editEntry.codes.size() > 1) {
        app.editEntry.codes.erase(app.editEntry.codes.begin() + i);
        app.editDirty = true;
      } else app.showToast("至少保留一条编码");
    }
    ImGui::PopID();
  }
  if (ImGui::Button("＋ 添加编码", ImVec2(120, 28))) {
    app.editEntry.codes.push_back("");
    app.editDirty = true;
  }
  ImGui::TextUnformatted("音标（可多个）");
  if (app.editEntry.phonetics.empty()) app.editEntry.phonetics.push_back("");
  for (std::size_t i = 0; i < app.editEntry.phonetics.size(); ++i) {
    ImGui::PushID(6100 + static_cast<int>(i));
    ImGui::SetNextItemWidth(-80);
    if (inputString("##phonetic", app.editEntry.phonetics[i], 200)) app.editDirty = true;
    ImGui::SameLine();
    if (ImGui::Button("删除", ImVec2(60, 28))) {
      if (app.editEntry.phonetics.size() > 1) {
        app.editEntry.phonetics.erase(app.editEntry.phonetics.begin() + i);
        app.editDirty = true;
      } else app.showToast("至少保留一个音标输入框");
    }
    ImGui::PopID();
  }
  if (ImGui::Button("＋ 添加音标", ImVec2(120, 28))) {
    app.editEntry.phonetics.push_back("");
    app.editDirty = true;
  }
  ImGui::TextDisabled("不校验格式，例如 /ˈæp.əl/");
  ImGui::Separator();

  if (app.editEntry.type == "text") {
    ImGui::TextUnformatted("文本");
    ImGui::SetNextItemWidth(-1);
    if (inputString("##text", app.editEntry.text)) app.editDirty = true;
  } else if (app.editEntry.type == "unicode") {
    ImGui::TextUnformatted("Unicode 码点（12ab / 0x12AB / 大写）");
    for (std::size_t i = 0; i < app.editEntry.codepoints.size(); ++i) {
      ImGui::PushID(7000 + static_cast<int>(i));
      ImGui::SetNextItemWidth(-80);
      if (inputString("##cp", app.editEntry.codepoints[i], 64)) app.editDirty = true;
      ImGui::SameLine();
      if (ImGui::Button("删除", ImVec2(60, 28))) {
        app.editEntry.codepoints.erase(app.editEntry.codepoints.begin() + i);
        app.editDirty = true;
      }
      ImGui::PopID();
    }
    if (ImGui::Button("＋ 添加码点", ImVec2(120, 28))) {
      app.editEntry.codepoints.push_back("");
      app.editDirty = true;
    }
    ImGui::TextDisabled("预览（实际 Unicode 字符）");
    const std::string preview = codepointsToUtf8(app.editEntry.codepoints);
    pushVocabFont(app);
    ImGui::TextUnformatted(preview.empty() ? "（无有效码点）" : preview.c_str());
    popVocabFont();
  } else if (app.editEntry.type == "combo") {
    ImGui::TextUnformatted("组合部分（按选择顺序拼接显示名）");
    if (ImGui::Button("打开统一选择器", ImVec2(160, 30))) app.openPicker();
    ImGui::SameLine();
    ImGui::TextDisabled("至少 2 个部分");
    for (std::size_t i = 0; i < app.editEntry.parts.size(); ++i) {
      const VocabEntry* part = app.vocabulary ? app.vocabulary->find(app.editEntry.parts[i]) : nullptr;
      if (!part) continue;
      ImGui::PushID(6000 + static_cast<int>(i));
      pushVocabFont(app);
      ImGui::TextUnformatted(displayName(*part, app.vocabulary->entries).c_str());
      popVocabFont();
      ImGui::SameLine();
      if (ImGui::Button("移除", ImVec2(60, 26))) {
        app.editEntry.parts.erase(app.editEntry.parts.begin() + i);
        app.editDirty = true;
      }
      ImGui::PopID();
    }
    std::string combined;
    if (app.vocabulary) for (const auto& id : app.editEntry.parts) {
      const VocabEntry* part = app.vocabulary->find(id);
      if (part && part->id != app.editEntry.id) combined += displayName(*part, app.vocabulary->entries);
    }
    ImGui::TextDisabled("组合预览");
    pushVocabFont(app);
    ImGui::TextUnformatted(combined.empty() ? "（尚未选择部分）" : combined.c_str());
    popVocabFont();
  } else {
    if (app.editEntry.image.empty()) {
      ImGui::TextDisabled("尚未设置自定义文字图片。");
      if (ImGui::Button("导入图片", ImVec2(130, 32))) {
        app.imageBrowserForEditor = true;
        app.openBrowser(App::BrowserMode::ImportImage);
      }
      ImGui::SameLine();
      if (ImGui::Button("手绘文字", ImVec2(130, 32))) app.openDrawPreset();
    } else {
      fs::path path = app.imageAbsolute(app.editEntry.image);
      SDL_Texture* texture = textureForImage(app.renderer, path, app.imageTextures);
      if (texture) {
        float width = 260.0f;
        float height = width * app.editEntry.imageHeight / std::max(1, app.editEntry.imageWidth);
        ImGui::Image((ImTextureID)(intptr_t)texture, ImVec2(width, height));
      } else {
        ImGui::TextDisabled("图片无法加载");
      }
      ImGui::TextDisabled("%s · %dx%d", app.editEntry.image.c_str(),
                          app.editEntry.imageWidth, app.editEntry.imageHeight);
      if (ImGui::Button("重新导入", ImVec2(110, 30))) {
        app.imageBrowserForEditor = true;
        app.openBrowser(App::BrowserMode::ImportImage);
      }
      ImGui::SameLine();
      if (ImGui::Button("重新绘制", ImVec2(110, 30))) app.openDrawPreset();
      ImGui::SameLine();
      if (ImGui::Button("移除", ImVec2(80, 30))) app.removeEditorImage();
    }
  }
  ImGui::Separator();
  ImGui::TextUnformatted("示例发音");
  {
    const std::string ttsText = app.ttsPhoneticText(app.editEntry);
    ImGui::TextDisabled("TTS 朗读音标：%s · %s · rate 0.85",
                        ttsText.empty() ? "（先填写音标或文本）" : ttsText.c_str(),
                        app.projectTtsLang().c_str());
    if (ImGui::Button("TTS 朗读音标##audio_tts_preview", ImVec2(140, 30))) {
      if (ttsText.empty()) app.showToast("请先填写音标或文本");
      else app.playTtsText(ttsText, app.projectTtsLang());
    }
    ImGui::SameLine();
    if (ImGui::Button("生成示例音频##audio_tts_generate", ImVec2(160, 30))) {
      app.generateTtsExampleAudio();
    }
    if (!ttsText.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("将保存为词条 audio + 时长/裁剪");
    }
  }
  if (app.editEntry.audio.empty()) {
    ImGui::TextDisabled("尚未设置示例发音（可选）。");
    if (ImGui::Button("导入音频", ImVec2(120, 30))) {
      app.audioBrowserForEditor = true;
      app.openBrowser(App::BrowserMode::ImportAudio);
    }
    ImGui::SameLine();
    if (ImGui::Button("录制音频", ImVec2(120, 30))) app.startRecording();
  } else {
    int duration = app.editEntry.audioDuration;
    if (duration <= 0) {
      loadAudioDuration(app.audioAbsolute(app.editEntry.audio), duration);
      app.editEntry.audioDuration = duration;
    }
    std::error_code ec;
    const auto size = fs::exists(app.audioAbsolute(app.editEntry.audio))
                          ? fs::file_size(app.audioAbsolute(app.editEntry.audio), ec) : 0;
    ImGui::TextDisabled("%s · %s · %llu bytes", app.editEntry.audio.c_str(),
                        formatDuration(duration).c_str(),
                        static_cast<unsigned long long>(size));
    const bool playingThis = app.audioPlaying && app.playingAudioFile == app.editEntry.audio;
    if (ImGui::Button(playingThis ? "停止" : "播放", ImVec2(90, 30))) {
      if (playingThis) app.stopAudioPlayback();
      else app.playAudioFile(app.editEntry.audio, static_cast<int>(app.editEntry.audioStart),
                             static_cast<int>(app.editEntry.audioEnd));
    }
    ImGui::SameLine();
    if (ImGui::Button("试听裁剪", ImVec2(110, 30))) {
      app.playAudioFile(app.editEntry.audio, static_cast<int>(app.editEntry.audioStart),
                        static_cast<int>(app.editEntry.audioEnd));
    }
    ImGui::SameLine();
    if (ImGui::Button("移除", ImVec2(70, 30))) app.removeEditorAudio();
    ImGui::SameLine();
    if (ImGui::Button("重新导入", ImVec2(100, 30))) {
      app.audioBrowserForEditor = true;
      app.openBrowser(App::BrowserMode::ImportAudio);
    }
    ImGui::SameLine();
    if (ImGui::Button("重录", ImVec2(70, 30))) app.startRecording();
    int startMs = static_cast<int>(app.editEntry.audioStart);
    int endMs = static_cast<int>(app.editEntry.audioEnd);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("开始##audio_start", &startMs, 0, std::max(0, duration))) {
      app.editEntry.audioStart = std::clamp(startMs, 0, std::max(0, duration));
      app.editDirty = true;
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("结束##audio_end", &endMs, 0, std::max(0, duration))) {
      app.editEntry.audioEnd = std::clamp(endMs, 0, std::max(0, duration));
      app.editDirty = true;
    }
    ImGui::TextDisabled("裁剪：%s → %s（至少 100ms）",
                        formatDuration(static_cast<int>(app.editEntry.audioStart)).c_str(),
                        formatDuration(static_cast<int>(app.editEntry.audioEnd)).c_str());
    if (app.editEntry.audioStart < 0.0 || app.editEntry.audioEnd <= app.editEntry.audioStart ||
        app.editEntry.audioEnd - app.editEntry.audioStart < 100.0 ||
        app.editEntry.audioEnd > duration) {
      ImGui::TextColored(ImVec4(0.8f, 0.25f, 0.2f, 1.0f), "裁剪区间无效");
    }
  }
  if (app.recording) {
    ImGui::TextColored(ImVec4(0.8f, 0.25f, 0.2f, 1.0f), "录制中… %.1f 秒",
                       ImGui::GetTime() - app.recordStart);
    if (ImGui::Button("停止录制", ImVec2(120, 30))) app.stopRecording();
  }
  if (app.focusAudioSection) ImGui::SetScrollHereY(1.0f);
}

void renderCourseResources(App& app);
void renderCourseVocabHints(App& app);

void renderResourcesWithPhase2(App& app) {
  if (app.resourceScopeCourse) {
    renderCourseResources(app);
    return;
  }
  if (ImGui::Button("← 结构", ImVec2(100, 30))) app.screen = App::Screen::Structure;
  ImGui::SameLine();
  ImGui::TextDisabled("项目资源（全局）");
  ImGui::Spacing();
  pageTitle("RESOURCES", "项目资源（全局）", "词汇、词性、字体与词汇音频/图片，所有课程共享。");
  ImGui::SameLine();
  const float audioButtonX = ImGui::GetWindowWidth() - 150;
  if (audioButtonX > 0) ImGui::SetCursorPosX(audioButtonX);
  if (ImGui::Button("音频管理##resources_audio", ImVec2(120, 30))) app.openAudios();
  app.ensureVocabularyLoaded();
  app.ensureImagesLoaded();
  app.ensureAudioLoaded();
  app.ensurePosLoaded();
  const std::size_t posCount = app.posStore ? app.posStore->entries.size() : 0;
  const std::size_t audioCount = app.audioStore
                                     ? app.audioStore->audios.size() +
                                           app.audioStore->unregisteredFiles().size()
                                     : 0;
  const std::size_t vocabCount = app.vocabulary ? app.vocabulary->entries.size() : 0;
  const std::size_t imageCount = app.imageStore
                                     ? app.imageStore->images.size() +
                                           app.imageStore->unregisteredFiles().size()
                                     : 0;
  std::string activeFont = "系统默认";
  if (app.fonts) {
    const FontEntry* active = app.fonts->find(app.fonts->active);
    if (active && app.fonts->activeFileValid()) activeFont = active->name;
  }
  ImGui::Spacing();
  if (ImGui::BeginTable("##resources2", 2, ImGuiTableFlags_SizingStretchSame)) {
    struct Card { const char* name; const char* letter; const char* desc; std::string meta; bool enabled; };
    Card cards[] = {
      {"词汇表", "V", "项目级共享词汇、编码与示例发音。", std::to_string(vocabCount) + " 条词汇", true},
      {"词性管理", "POS", "项目级词性名称、描述与编码。", std::to_string(posCount) + " 个词性", true},
      {"字体管理", "F", "导入 TTF/OTF/TTC，仅词汇内容应用字体。", "当前：" + activeFont, true},
      {"词汇图片", "P", "项目级词汇图片导入、编码与引用。",
       std::to_string(imageCount) + " 张图片", true},
      {"词汇音频", "A", "项目级词汇音频导入、编码与引用。",
       std::to_string(audioCount) + " 段音频", true},
    };
    for (const auto& card : cards) {
      ImGui::TableNextColumn();
      ImGui::PushID(card.name);
      ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
      ImGui::BeginChild("##resource", ImVec2(0, 150), ImGuiChildFlags_Borders);
      ImGui::SetCursorPos(ImVec2(14, 12));
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_CheckMark]);
      ImGui::TextUnformatted(card.letter);
      ImGui::PopStyleColor();
      ImGui::SameLine();
      ImGui::TextUnformatted(card.name);
      ImGui::SetCursorPosX(14);
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
      ImGui::TextWrapped("%s", card.desc);
      ImGui::PopStyleColor();
      ImGui::SetCursorPos(ImVec2(14, 86));
      ImGui::TextDisabled("%s", card.meta.c_str());
      ImGui::SetCursorPos(ImVec2(14, 112));
      if (card.enabled) {
        if (ImGui::Button("打开", ImVec2(90, 28))) {
          if (std::string(card.name) == "词汇表") app.openVocabulary();
          else if (std::string(card.name) == "字体管理") app.openFonts();
          else if (std::string(card.name) == "词性管理") app.openPos();
          else if (std::string(card.name) == "词汇图片") app.openImages();
          else if (std::string(card.name) == "词汇音频") app.openAudios();
        }
      } else {
        ImGui::TextDisabled("后续阶段");
      }
      ImGui::EndChild();
      ImGui::PopStyleColor();
      ImGui::PopID();
      ImGui::Spacing();
    }
    ImGui::EndTable();
  }
}

void renderCourseResources(App& app) {
  Course* course = app.selectedCourse();
  if (!course) {
    ImGui::TextDisabled("课程不存在");
    if (ImGui::Button("← 结构", ImVec2(100, 30))) app.screen = App::Screen::Structure;
    return;
  }
  if (ImGui::Button("← 课程", ImVec2(100, 30))) app.screen = App::Screen::Course;
  ImGui::SameLine();
  ImGui::TextDisabled("%s / 课程资源（仅本课程题目）", course->name.c_str());
  ImGui::Spacing();
  app.ensureCourseAudioLoaded();
  app.ensureCourseImagesLoaded();
  app.ensureCourseVocabHintsLoaded();
  const int hintCount = static_cast<int>(app.courseVocabHints.size());
  int count = 0;
  if (app.courseAudioStore) {
    count = static_cast<int>(app.courseAudioStore->audios.size() +
                             app.courseAudioStore->unregisteredFiles().size());
  }
  int imageCount = 0;
  if (app.courseImageStore) {
    imageCount = static_cast<int>(app.courseImageStore->images.size() +
                                  app.courseImageStore->unregisteredFiles().size());
  }
  pageTitle("COURSE RESOURCES", "课程资源",
            std::to_string(count) + " 段题目音频 · " + std::to_string(imageCount) +
                " 张题目图片 · " + std::to_string(hintCount) + " 个词汇提示覆盖 · 仅本课程");
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 460;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("打开课程音频管理", ImVec2(200, 34))) app.openCourseAudios();
  ImGui::SameLine();
  if (ImGui::Button("打开课程题目图片", ImVec2(200, 34))) app.openCourseImages();
  ImGui::TextWrapped("这里只出现本课程题目引用的音频与图片。词汇、词性、字体与词汇音频/图片属于项目资源，请从项目结构进入「项目资源」。");
  ImGui::Spacing();
  ImGui::BeginChild("##course_vocab_hints_entry", ImVec2(0, 94), ImGuiChildFlags_Borders);
  ImGui::SetCursorPos(ImVec2(14, 10));
  ImGui::TextUnformatted("词汇提示覆盖");
  ImGui::SameLine();
  ImGui::TextDisabled("%d 个词 · 仅本课程复习点词生效", hintCount);
  ImGui::SetCursorPos(ImVec2(14, 38));
  ImGui::TextWrapped("为全局词汇设置本课程专用提示正文；未覆盖的词仍使用全局音标/词性/释义。自测不显示提示。");
  ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - 200, 32));
  if (ImGui::Button("管理词汇提示覆盖##course_vocab_hints", ImVec2(180, 34))) {
    app.openCourseVocabHints();
  }
  ImGui::EndChild();
  ImGui::Spacing();
  if (!app.courseAudioStore) {
    ImGui::TextDisabled("课程音频数据不可用");
    return;
  }
  if (app.courseAudioStore->audios.empty() && app.courseAudioStore->unregisteredFiles().empty()) {
    ImGui::Dummy(ImVec2(0, 40));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 150);
    ImGui::TextDisabled("本课程还没有题目音频。");
    return;
  }
  std::map<std::string, int> refs;
  for (const auto& question : course->questions) {
    if (!question.audio.empty()) refs[question.audio]++;
  }
  for (const auto& audio : app.courseAudioStore->audios) {
    ImGui::PushID(audio.id.c_str());
    ImGui::BeginChild("##course_audio", ImVec2(0, 54), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(14, 8));
    ImGui::TextUnformatted(audio.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s · %s", audio.file.c_str(), formatDuration(audio.duration).c_str());
    ImGui::SameLine();
    const auto it = refs.find(audio.file);
    ImGui::TextDisabled("被本课程 %d 道题目引用", it == refs.end() ? 0 : it->second);
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 110);
    if (ImGui::Button("播放", ImVec2(82, 28))) {
      app.playAudioFile(audio.file, 0, audio.duration);
    }
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

void renderCourseVocabHints(App& app) {
  Course* course = app.selectedCourse();
  if (!course) {
    ImGui::TextDisabled("课程不存在");
    if (ImGui::Button("← 课程资源", ImVec2(120, 30))) app.screen = App::Screen::Resources;
    return;
  }
  if (ImGui::Button("← 课程资源", ImVec2(120, 30))) app.screen = App::Screen::Resources;
  ImGui::SameLine();
  ImGui::TextDisabled("%s / 词汇提示覆盖", course->name.c_str());
  ImGui::Spacing();
  app.ensureVocabularyLoaded();
  app.ensureCourseVocabHintsLoaded();
  const int count = static_cast<int>(app.courseVocabHints.size());
  pageTitle("COURSE RESOURCES", "词汇提示覆盖",
            std::to_string(count) + " 个词 · 仅本课程复习点词生效");
  ImGui::TextWrapped("只替换本课程复习点词后的提示正文；标题、图片和音频仍来自全局词汇。"
                     "未覆盖的词显示全局音标/词性/释义；自测不显示任何提示。");
  ImGui::Spacing();
  if (ImGui::Button("＋ 添加覆盖##add_vocab_hint", ImVec2(150, 36))) {
    app.vocabHintPickerOpen = true;
    app.vocabHintSearch[0] = 0;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("从项目全局词汇中选择，支持搜索。");
  ImGui::Spacing();
  if (app.courseVocabHints.empty()) {
    ImGui::BeginChild("##vocab_hints_empty", ImVec2(0, 100), ImGuiChildFlags_Borders);
    ImGui::SetCursorPos(ImVec2(18, 22));
    ImGui::TextDisabled("本课程还没有自定义词汇提示。");
    ImGui::SetCursorPos(ImVec2(18, 46));
    ImGui::TextWrapped("添加后仅在本课程复习点词时生效，不会修改 vocabulary.json。");
    ImGui::EndChild();
  }
  for (auto it = app.courseVocabHints.begin(); it != app.courseVocabHints.end(); ++it) {
    const std::string vocabId = it->first;
    const VocabEntry* entry = app.vocabulary ? app.vocabulary->find(vocabId) : nullptr;
    const std::string word = entry
        ? displayName(*entry, app.vocabulary->entries) : "〔词汇已删除〕";
    std::string summary = it->second;
    for (char& ch : summary) if (ch == '\n' || ch == '\r') ch = ' ';
    if (summary.size() > 110) summary = summary.substr(0, 110) + "…";
    ImGui::PushID(vocabId.c_str());
    ImGui::BeginChild("##vocab_hint_row", ImVec2(0, 92), ImGuiChildFlags_Borders);
    ImGui::SetCursorPos(ImVec2(14, 10));
    ImGui::TextUnformatted(word.c_str());
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.18f, 0.43f, 0.92f, 1), "本课程自定义提示");
    ImGui::SetCursorPos(ImVec2(14, 34));
    ImGui::TextWrapped("%s", summary.c_str());
    ImGui::SetCursorPos(ImVec2(14, 60));
    if (ImGui::Button("编辑提示", ImVec2(100, 26))) {
      app.vocabHintEditId = vocabId;
      std::snprintf(app.vocabHintEditBody, sizeof(app.vocabHintEditBody), "%s",
                    it->second.c_str());
      app.vocabHintEditorOpen = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("清除覆盖", ImVec2(100, 26))) {
      app.vocabHintDeleteId = vocabId;
      app.vocabHintDeleteOpen = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("清除后恢复全局提示");
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::Spacing();
  }

  if (app.vocabHintPickerOpen) {
    if (!ImGui::IsPopupOpen("选择词汇##vocab_hint_picker")) {
      ImGui::OpenPopup("选择词汇##vocab_hint_picker");
    }
    ImGui::SetNextWindowSize(ImVec2(620, 520), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("选择词汇##vocab_hint_picker", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextWrapped("搜索项目全局词汇；选择一个词后编辑本课程提示正文。");
      ImGui::SetNextItemWidth(-1);
      ImGui::InputTextWithHint("##vocab_hint_search", "搜索词形 / 编码",
                               app.vocabHintSearch, sizeof(app.vocabHintSearch));
      std::string query = app.vocabHintSearch;
      std::transform(query.begin(), query.end(), query.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      int shown = 0;
      ImGui::BeginChild("##vocab_hint_pick_list", ImVec2(580, 340), ImGuiChildFlags_Borders);
      if (app.vocabulary) {
        for (const auto& entry : app.vocabulary->entries) {
          if (shown >= 80) break;
          const std::string name = displayName(entry, app.vocabulary->entries);
          std::string lowerName = name;
          std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
          bool match = query.empty() || lowerName.find(query) != std::string::npos;
          if (!match) {
            for (const auto& code : entry.codes) {
              std::string value = code;
              std::transform(value.begin(), value.end(), value.begin(),
                             [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
              if (value.find(query) != std::string::npos) { match = true; break; }
            }
          }
          if (!match) continue;
          ++shown;
          ImGui::PushID(entry.id.c_str());
          const std::string label = name + "##pick";
          if (ImGui::Selectable(label.c_str(), false, 0, ImVec2(0, 30))) {
            app.vocabHintEditId = entry.id;
            const auto current = app.courseVocabHints.find(entry.id);
            std::snprintf(app.vocabHintEditBody, sizeof(app.vocabHintEditBody), "%s",
                          current == app.courseVocabHints.end() ? "" : current->second.c_str());
            app.vocabHintPickerOpen = false;
            app.vocabHintEditorOpen = true;
            ImGui::CloseCurrentPopup();
          }
          if (!entry.codes.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", entry.codes.front().c_str());
          }
          ImGui::PopID();
        }
      }
      if (shown == 0) ImGui::TextDisabled("没有匹配词汇，请调整搜索。");
      ImGui::EndChild();
      if (ImGui::Button("取消##vocab_hint_pick_cancel", ImVec2(100, 32))) {
        app.vocabHintPickerOpen = false;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
  }

  if (app.vocabHintEditorOpen) {
    if (!ImGui::IsPopupOpen("编辑词汇提示##vocab_hint_editor")) {
      ImGui::OpenPopup("编辑词汇提示##vocab_hint_editor");
    }
    ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("编辑词汇提示##vocab_hint_editor", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      const VocabEntry* entry = app.vocabulary ? app.vocabulary->find(app.vocabHintEditId) : nullptr;
      if (!entry) {
        ImGui::TextDisabled("词汇不存在，无法编辑。");
        if (ImGui::Button("关闭##vocab_hint_editor_missing", ImVec2(100, 32))) {
          app.vocabHintEditorOpen = false;
          ImGui::CloseCurrentPopup();
        }
      } else {
        ImGui::TextUnformatted(displayName(*entry, app.vocabulary->entries).c_str());
        ImGui::TextDisabled("标题和全局音标/图片/音频保持；正文仅在本课程复习点词时使用。");
        ImGui::Spacing();
        ImGui::TextUnformatted("自定义提示正文（支持多行）");
        ImGui::InputTextMultiline("##vocab_hint_body", app.vocabHintEditBody,
                                  sizeof(app.vocabHintEditBody), ImVec2(520, 180));
        ImGui::Spacing();
        if (ImGui::Button("保存##vocab_hint_save", ImVec2(110, 34))) {
          const std::string body = trimCopy(app.vocabHintEditBody);
          if (body.empty()) {
            app.showToast("提示正文不能为空");
          } else {
            const auto old = app.courseVocabHints;
            app.courseVocabHints[app.vocabHintEditId] = body;
            if (!app.saveCourseVocabHints()) {
              app.courseVocabHints = old;
              app.showToast("保存词汇提示失败");
            } else {
              app.vocabHintEditorOpen = false;
              app.showToast("已保存本课程提示");
              ImGui::CloseCurrentPopup();
            }
          }
        }
        ImGui::SameLine();
        if (ImGui::Button("清除覆盖##vocab_hint_clear", ImVec2(110, 34))) {
          const auto old = app.courseVocabHints;
          app.courseVocabHints.erase(app.vocabHintEditId);
          if (!app.saveCourseVocabHints()) {
            app.courseVocabHints = old;
            app.showToast("清除词汇提示失败");
          } else {
            app.vocabHintEditorOpen = false;
            app.showToast("已清除，恢复全局提示");
            ImGui::CloseCurrentPopup();
          }
        }
        ImGui::SameLine();
        if (ImGui::Button("取消##vocab_hint_cancel", ImVec2(90, 34))) {
          app.vocabHintEditorOpen = false;
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::EndPopup();
    }
  }

  if (app.vocabHintDeleteOpen) {
    if (!ImGui::IsPopupOpen("清除提示覆盖##vocab_hint_delete")) {
      ImGui::OpenPopup("清除提示覆盖##vocab_hint_delete");
    }
    if (ImGui::BeginPopupModal("清除提示覆盖##vocab_hint_delete", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      const VocabEntry* entry = app.vocabulary ? app.vocabulary->find(app.vocabHintDeleteId) : nullptr;
      const std::string word = entry ? displayName(*entry, app.vocabulary->entries) : app.vocabHintDeleteId;
      ImGui::TextWrapped("清除「%s」在本课程的自定义提示？清除后恢复全局提示。", word.c_str());
      if (ImGui::Button("清除##vocab_hint_delete_yes", ImVec2(100, 32))) {
        const auto old = app.courseVocabHints;
        app.courseVocabHints.erase(app.vocabHintDeleteId);
        if (!app.saveCourseVocabHints()) {
          app.courseVocabHints = old;
          app.showToast("清除词汇提示失败");
        } else {
          app.showToast("已清除，恢复全局提示");
          app.vocabHintDeleteOpen = false;
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("取消##vocab_hint_delete_no", ImVec2(90, 32))) {
        app.vocabHintDeleteOpen = false;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
  }
}

std::string posMeaningSummary(App& app, const VocabEntry& entry) {
  app.ensurePosLoaded();
  std::string summary;
  if (app.posStore) {
    for (const auto& group : entry.posMeanings) {
      const PosEntry* pos = app.posStore->find(group.posId);
      if (!pos) continue;
      if (!summary.empty()) summary += "；";
      summary += pos->name + "：";
      bool first = true;
      for (const auto& meaning : group.meanings) {
        if (meaning.empty()) continue;
        if (!first) summary += "、";
        summary += meaning;
        first = false;
      }
    }
  }
  if (summary.empty()) {
    for (const auto& meaning : entry.meanings) {
      if (meaning.empty()) continue;
      if (!summary.empty()) summary += " / ";
      summary += meaning;
    }
  }
  return summary.empty() ? "未填写" : summary;
}

std::string phoneticsText(const VocabEntry& entry) {
  std::string result;
  if (!entry.phonetics.empty()) {
    for (const auto& value : entry.phonetics) {
      if (value.empty()) continue;
      if (!result.empty()) result += " / ";
      result += value;
    }
  } else if (!entry.phonetic.empty()) {
    result = entry.phonetic;
  }
  return result;
}

std::string posBadgeText(App& app, const VocabEntry& entry) {
  app.ensurePosLoaded();
  std::string badges;
  if (app.posStore) {
    for (const auto& group : entry.posMeanings) {
      const PosEntry* pos = app.posStore->find(group.posId);
      if (!pos) continue;
      if (!badges.empty()) badges += "  ";
      badges += "[" + pos->name + (pos->code.empty() ? "" : " " + pos->code) + "]";
    }
  }
  return badges;
}

void renderVocabulary(App& app) {
  if (app.vocabScrollTop) {
    ImGui::SetScrollY(0.0f);
    app.vocabScrollTop = false;
  }
  if (ImGui::Button("← 资源", ImVec2(100, 30))) app.screen = App::Screen::Resources;
  ImGui::SameLine();
  ImGui::TextDisabled("%s / 词汇表", app.project.name.c_str());
  ImGui::Spacing();
  app.ensureVocabularyLoaded();
  app.ensurePosLoaded();
  const std::size_t count = app.vocabulary ? app.vocabulary->entries.size() : 0;
  pageTitle("VOCABULARY", "词汇表", std::to_string(count) + " 条项目级词汇");
  const float right = ImGui::GetWindowWidth() - 430;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("导入词表", ImVec2(90, 34))) {
    app.lexiconMode = LexiconImportMode::Skip;
    app.openBrowser(App::BrowserMode::ImportLexicon);
  }
  ImGui::SameLine();
  if (ImGui::Button("覆盖合并", ImVec2(90, 34))) {
    app.lexiconMode = LexiconImportMode::Overwrite;
    app.openBrowser(App::BrowserMode::ImportLexicon);
  }
  ImGui::SameLine();
  if (ImGui::Button("合并释义", ImVec2(90, 34))) {
    app.lexiconMode = LexiconImportMode::Merge;
    app.openBrowser(App::BrowserMode::ImportLexicon);
  }
  ImGui::SameLine();
  if (ImGui::Button("＋ 新建词汇", ImVec2(120, 34))) app.startNewVocabulary();
  ImGui::Spacing();
  ImGui::TextDisabled("搜索显示名 / 编码 / 音标 / 释义 / 词性");
  ImGui::SetNextItemWidth(-1);
  if (ImGui::InputText("##vocab_search", app.vocabSearch, sizeof(app.vocabSearch))) {
    app.vocabPage = 1;
  }
  std::string query = app.vocabSearch;
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  auto lowerText = [](std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
  };
  std::vector<const VocabEntry*> matches;
  if (app.vocabulary) {
    for (const auto& entry : app.vocabulary->entries) {
      bool match = query.empty();
      if (!match && lowerText(displayName(entry, app.vocabulary->entries)).find(query) != std::string::npos)
        match = true;
      if (!match && entry.text.size() && lowerText(entry.text).find(query) != std::string::npos)
        match = true;
      if (!match && !phoneticsText(entry).empty() &&
          lowerText(phoneticsText(entry)).find(query) != std::string::npos) match = true;
      if (!match) for (const auto& code : entry.codes)
        if (lowerText(code).find(query) != std::string::npos) match = true;
      if (!match) for (const auto& meaning : entry.meanings)
        if (lowerText(meaning).find(query) != std::string::npos) match = true;
      if (!match && app.posStore) for (const auto& group : entry.posMeanings) {
        const PosEntry* pos = app.posStore->find(group.posId);
        if (pos && (lowerText(pos->name).find(query) != std::string::npos ||
                    lowerText(pos->code).find(query) != std::string::npos)) match = true;
      }
      if (match) matches.push_back(&entry);
    }
  }
  if (count == 0) {
    ImGui::Dummy(ImVec2(0, 40));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 120);
    ImGui::TextDisabled("还没有词汇，点击右上角新建。");
    return;
  }
  if (matches.empty()) {
    ImGui::Dummy(ImVec2(0, 24));
    ImGui::TextDisabled("没有匹配的词汇");
    return;
  }
  constexpr int kPageSize = 50;
  int pageCount = static_cast<int>((matches.size() + kPageSize - 1) / kPageSize);
  if (app.vocabPage < 1) app.vocabPage = 1;
  if (app.vocabPage > pageCount) app.vocabPage = pageCount;
  ImGui::TextDisabled("%s %zu 条 · 第 %d/%d 页", query.empty() ? "共" : "匹配",
                      matches.size(), app.vocabPage, pageCount);
  if (ImGui::Button("← 上一页", ImVec2(90, 28)) && app.vocabPage > 1) {
    app.vocabPage--;
  }
  ImGui::SameLine();
  ImGui::TextDisabled("第 %d / %d 页", app.vocabPage, pageCount);
  ImGui::SameLine();
  if (ImGui::Button("下一页 →", ImVec2(90, 28)) && app.vocabPage < pageCount) {
    app.vocabPage++;
  }
  if (pageCount > 1) {
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderInt("##vocab_page_slider", &app.vocabPage, 1, pageCount)) {
      // Slider jumps immediately.
    }
  }
  const std::size_t start = static_cast<std::size_t>(app.vocabPage - 1) * kPageSize;
  const std::size_t shown = std::min<std::size_t>(kPageSize, matches.size() - start);
  for (std::size_t rowIndex = 0; rowIndex < shown; ++rowIndex) {
    const auto& entry = *matches[start + rowIndex];
    ImGui::PushID(entry.id.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##vrow", ImVec2(0, 86), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    const std::string name = displayName(entry, app.vocabulary->entries);
    const char* typeLabel = entry.type == "text" ? "文本" : entry.type == "unicode"
                                ? "Unicode" : entry.type == "combo" ? "组合" : "自定义文字";
    ImGui::SetCursorPos(ImVec2(12, 8));
    ImGui::TextDisabled("%s", typeLabel);
    ImGui::SameLine();
    ImGui::SetCursorPosX(100);
    pushVocabFont(app);
    if (ImGui::Selectable(name.c_str(), false, ImGuiSelectableFlags_AllowOverlap, ImVec2(500, 0)))
      app.editVocabulary(entry.id);
    popVocabFont();
    ImGui::SameLine();
    std::string codes;
    for (const auto& code : entry.codes) {
      if (code.empty()) continue;
      if (!codes.empty()) codes += " / ";
      codes += code;
    }
    ImGui::TextDisabled("编码：%s", codes.empty() ? "未设置" : codes.c_str());
    const std::string allPhonetics = phoneticsText(entry);
    if (!allPhonetics.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("音标：%s", allPhonetics.c_str());
    }
    ImGui::SetCursorPosX(12);
    ImGui::TextDisabled("释义：%s", posMeaningSummary(app, entry).c_str());
    const std::string badges = posBadgeText(app, entry);
    if (!badges.empty()) {
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(0.2f, 0.45f, 0.85f, 1.0f), "%s", badges.c_str());
    }
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 48);
    if (ImGui::Button("⋯", ImVec2(30, 26))) ImGui::OpenPopup("##vmenu");
    if (ImGui::BeginPopup("##vmenu")) {
      if (ImGui::MenuItem("编辑")) app.editVocabulary(entry.id);
      ImGui::Separator();
      if (ImGui::MenuItem("删除"))
        app.openModalConfirm(App::ModalKind::ConfirmVocabulary, "删除词汇",
                             "确定删除「" + name + "」吗？", entry.id);
      ImGui::EndPopup();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

void renderFonts(App& app) {
  if (ImGui::Button("← 资源", ImVec2(100, 30))) app.screen = App::Screen::Resources;
  ImGui::SameLine();
  ImGui::TextDisabled("%s / 字体", app.project.name.c_str());
  ImGui::Spacing();
  app.ensureVocabularyLoaded();
  const std::size_t count = app.fonts ? app.fonts->fonts.size() : 0;
  std::string activeName = "系统默认";
  if (app.fonts) {
    const FontEntry* active = app.fonts->find(app.fonts->active);
    if (active && app.fonts->activeFileValid()) activeName = active->name;
  }
  pageTitle("FONTS", "字体管理", std::to_string(count) + " 个导入字体 · 当前：" + activeName);
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 180;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("＋ 导入字体", ImVec2(150, 34))) app.openBrowser(App::BrowserMode::ImportFont);
  ImGui::Spacing();

  auto fontRow = [&](const std::string& id, const std::string& name, const std::string& meta) {
    ImGui::PushID(id.empty() ? "system" : id.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##font_row", ImVec2(0, 112), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(12, 10));
    ImGui::TextUnformatted(name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", meta.c_str());
    if (!id.empty() && app.fonts) {
      char codeBuf[256];
      std::snprintf(codeBuf, sizeof(codeBuf), "%s",
                    app.fonts->find(id) ? app.fonts->find(id)->code.c_str() : "");
      ImGui::SetCursorPosX(12);
      ImGui::SetNextItemWidth(220);
      ImGui::InputTextWithHint("##font_code", "字体编码（可留空）", codeBuf,
                               sizeof(codeBuf));
      if (ImGui::IsItemDeactivatedAfterEdit()) {
        if (!app.fonts->setCode(id, codeBuf)) app.showToast("字体编码重复或保存失败");
      }
      ImGui::SameLine();
      ImGui::TextDisabled("编码用于 #<font#编码#文本#>");
    }
    ImGui::SetCursorPos(ImVec2(12, 42));
    if (!id.empty() && app.fonts && app.fonts->active == id &&
        app.fonts->activeFileValid()) {
      ImGui::TextDisabled("当前字体");
      ImGui::SameLine();
    } else {
      if (ImGui::Button("设为当前", ImVec2(100, 26))) app.applyFontActive(id);
      ImGui::SameLine();
    }
    if (!id.empty()) {
      if (ImGui::Button("删除", ImVec2(70, 26))) {
        app.openModalConfirm(App::ModalKind::ConfirmFont, "删除字体",
                             "确定删除该字体吗？当前字体会回退到系统默认。", id);
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  };
  fontRow("", "系统默认", "不应用项目字体");
  if (app.fonts) {
    for (const auto& font : app.fonts->fonts) {
      std::string meta = (font.code.empty() ? "编码：未设置" : "编码：" + font.code)
          + " · " + font.file;
      std::error_code ec;
      fs::path path = app.fonts->fontPath(font);
      if (fs::exists(path)) meta += " · " + std::to_string(fs::file_size(path, ec)) + " bytes";
      fontRow(font.id, font.name, meta);
    }
  }
  if (count == 0) ImGui::TextDisabled("尚未导入项目字体；当前使用系统默认。");
}

void renderPicker(App& app) {
  if (!app.pickerOpen) return;
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  const float windowW = std::min(760.0f, std::max(420.0f, display.x - 40.0f));
  const float windowH = std::min(700.0f, std::max(420.0f, display.y - 40.0f));
  const float listH = std::max(150.0f, windowH - 250.0f);
  ImGui::SetNextWindowPos(ImVec2((display.x - windowW) * 0.5f,
                                 (display.y - windowH) * 0.5f),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(windowW, windowH), ImGuiCond_Always);
  bool open = app.pickerOpen;
  if (!ImGui::Begin("选择词汇##picker", &open,
                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::End();
    app.pickerOpen = open;
    return;
  }
  ImGui::TextDisabled("搜索编码 / 文本 / 音标 / 释义 / 词性 / 显示名");
  ImGui::SetNextItemWidth(-120);
  if (ImGui::InputText("##picker_search", app.pickerSearch, sizeof(app.pickerSearch))) {
    app.pickerPage = 1;
  }
  ImGui::SameLine();
  ImGui::Text("已选 %zu", app.pickerSelected.size());
  ImGui::Spacing();
  std::string query = app.pickerSearch;
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  auto lower = [](std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
  };
  std::vector<const VocabEntry*> matches;
  if (app.vocabulary) {
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.id == app.editEntry.id) continue;
      const std::string name = displayName(entry, app.vocabulary->entries);
      bool match = query.empty();
      if (!match && lower(name).find(query) != std::string::npos) match = true;
      if (!match) for (const auto& code : entry.codes)
        if (lower(code).find(query) != std::string::npos) match = true;
      if (!match && lower(entry.text).find(query) != std::string::npos) match = true;
      if (!match && lower(phoneticsText(entry)).find(query) != std::string::npos) match = true;
      if (!match) for (const auto& meaning : entry.meanings)
        if (lower(meaning).find(query) != std::string::npos) match = true;
      if (!match && app.posStore) {
        for (const auto& group : entry.posMeanings) {
          const PosEntry* pos = app.posStore->find(group.posId);
          if (pos && (lower(pos->name).find(query) != std::string::npos ||
                      lower(pos->code).find(query) != std::string::npos)) match = true;
        }
      }
      if (!match) for (const auto& cp : entry.codepoints) {
        if (lower(cp).find(query) != std::string::npos ||
            lower("0x" + cp).find(query) != std::string::npos ||
            lower(codepointsToUtf8({cp})).find(query) != std::string::npos) match = true;
      }
      if (!match) {
        for (const auto& code : entry.codes) {
          const std::string normalized = normalizeCodepoint(code);
          if (!normalized.empty() && lower(normalized).find(query) != std::string::npos) match = true;
        }
      }
      if (match) matches.push_back(&entry);
    }
  }
  constexpr int kPickerPageSize = 50;
  int pageCount = static_cast<int>((matches.size() + kPickerPageSize - 1) / kPickerPageSize);
  if (pageCount < 1) pageCount = 1;
  if (app.pickerPage < 1) app.pickerPage = 1;
  if (app.pickerPage > pageCount) app.pickerPage = pageCount;
  ImGui::TextDisabled("第 %d / %d 页 · 共 %zu 个匹配", app.pickerPage, pageCount, matches.size());
  if (ImGui::Button("← 上一页", ImVec2(90, 26)) && app.pickerPage > 1) app.pickerPage--;
  ImGui::SameLine();
  if (ImGui::Button("下一页 →", ImVec2(90, 26)) && app.pickerPage < pageCount) app.pickerPage++;
  if (pageCount > 1) {
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderInt("##picker_page_slider", &app.pickerPage, 1, pageCount);
  }
  ImGui::BeginChild("##picker_list", ImVec2(0, listH), ImGuiChildFlags_Borders);
  const std::size_t start = static_cast<std::size_t>(app.pickerPage - 1) * kPickerPageSize;
  const std::size_t end = std::min<std::size_t>(start + kPickerPageSize, matches.size());
  for (std::size_t index = start; index < end; ++index) {
    const auto& entry = *matches[index];
    const std::string name = displayName(entry, app.vocabulary->entries);
    bool selected = std::find(app.pickerSelected.begin(), app.pickerSelected.end(),
                              entry.id) != app.pickerSelected.end();
    ImGui::PushID(entry.id.c_str());
    if (ImGui::Selectable(("##pick_" + entry.id).c_str(), selected, 0, ImVec2(0, 66))) {
      auto it = std::find(app.pickerSelected.begin(), app.pickerSelected.end(), entry.id);
      if (it == app.pickerSelected.end()) app.pickerSelected.push_back(entry.id);
      else app.pickerSelected.erase(it);
    }
    ImGui::SameLine();
    const char* typeLabel = entry.type == "text" ? "文本" : entry.type == "unicode"
                                ? "Unicode" : entry.type == "combo" ? "组合" : "自定义文字";
    ImGui::TextDisabled("%s", typeLabel);
    ImGui::SameLine();
    pushVocabFont(app);
    ImGui::TextUnformatted(name.c_str());
    popVocabFont();
    ImGui::SameLine();
    std::string codes;
    for (const auto& code : entry.codes) { if (!codes.empty()) codes += " / "; codes += code; }
    ImGui::TextDisabled("%s", codes.c_str());
    const std::string pickerPhonetics = phoneticsText(entry);
    if (!pickerPhonetics.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("音标：%s", pickerPhonetics.c_str());
    }
    const std::string pickerBadges = posBadgeText(app, entry);
    if (!pickerBadges.empty()) {
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(0.2f, 0.45f, 0.85f, 1.0f), "%s", pickerBadges.c_str());
    }
    ImGui::SameLine();
    ImGui::TextDisabled("释义：%s", posMeaningSummary(app, entry).c_str());
    ImGui::PopID();
  }
  ImGui::EndChild();
  ImGui::Spacing();
  if (ImGui::Button("取消", ImVec2(110, 34))) {
    app.pickerOpen = false;
    app.pickerForBlocks = false;
    app.pickerForTypePrompt = false;
    app.pickerForListenAudio = false;
    app.pickerForListenOption = false;
    app.pickerForChoiceOption = false;
    app.pickerForMatchSide = false;
    open = false;
  }
  ImGui::SameLine();
  if (ImGui::Button("确定", ImVec2(120, 34))) {
    if (app.pickerForMatchSide) {
      if (app.matchPickPair >= 0 &&
          app.matchPickPair < static_cast<int>(app.editQuestion.pairs.size()) &&
          app.vocabulary) {
        auto& pair = app.editQuestion.pairs[app.matchPickPair];
        auto& items = app.matchPickSide == "l" ? pair.leftItems : pair.rightItems;
        app.insertSelectedTokens("match:" + std::to_string(app.matchPickPair) + ":" +
                                 app.matchPickSide, app.pickerSelected, items, nullptr, 0, false);
        const std::string mirrored = app.tokenRenderItems(items);
        if (app.matchPickSide == "l") pair.left = mirrored;
        else pair.right = mirrored;
        app.questionDirty = true;
      }
      app.pickerForMatchSide = false;
    } else if (app.pickerForClozeWord) {
      if (app.clozePickIndex >= -1 && app.clozePickIndex < 4 && app.vocabulary) {
        std::vector<QuestionOptionItem>* target = nullptr;
        if (app.clozePickIndex == -1) target = &app.clozePromptItems;
        else {
          while (app.clozeCandidateItems.size() < 4) app.clozeCandidateItems.push_back({});
          target = &app.clozeCandidateItems[app.clozePickIndex];
        }
        if (app.clozePickIndex == -1) {
          app.insertSelectedTokens("cloze:prompt", app.pickerSelected, *target,
                                   app.clozePromptInput, sizeof(app.clozePromptInput), false);
        } else {
          app.insertSelectedTokens("cloze:" + std::to_string(app.clozePickIndex),
                                   app.pickerSelected, *target,
                                   app.clozeOptionsInput[app.clozePickIndex],
                                   sizeof(app.clozeOptionsInput[app.clozePickIndex]), false);
        }
        app.questionDirty = true;
      }
      app.pickerForClozeWord = false;
    } else if (app.pickerForChoiceOption) {
      if (app.choiceOptionPickIndex >= 0 && app.choiceOptionPickIndex < 4 && app.vocabulary) {
        while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
        app.insertSelectedTokens("choice:" + std::to_string(app.choiceOptionPickIndex),
                                 app.pickerSelected,
                                 app.editQuestion.optionItems[app.choiceOptionPickIndex],
                                 app.questionOptions[app.choiceOptionPickIndex],
                                 sizeof(app.questionOptions[app.choiceOptionPickIndex]), true);
        app.questionDirty = true;
      }
      app.pickerForChoiceOption = false;
    } else if (app.pickerForCardWord) {
      if (!app.pickerSelected.empty() && app.vocabulary) {
        for (const auto& entry : app.vocabulary->entries) {
          if (entry.id != app.pickerSelected.front()) continue;
          std::string word = app.vocabWordMirror(entry);
          if (entry.type == "image") {
            app.editQuestion.card.wordVocabId = entry.id;
          } else {
            app.editQuestion.card.wordVocabId.clear();
          }
          std::string pron;
          if (!entry.phonetics.empty()) {
            for (std::size_t i = 0; i < entry.phonetics.size(); ++i) {
              if (i) pron += " / ";
              pron += entry.phonetics[i];
            }
          } else pron = entry.phonetic;
          std::string def = posMeaningSummary(app, entry);
          std::snprintf(app.cardWordInput, sizeof(app.cardWordInput), "%s", word.c_str());
          std::snprintf(app.cardPronInput, sizeof(app.cardPronInput), "%s", pron.c_str());
          std::snprintf(app.cardDefInput, sizeof(app.cardDefInput), "%s", def.c_str());
          app.questionDirty = true;
          break;
        }
      }
      app.pickerForCardWord = false;
    } else if (app.pickerForListenOption) {
      if (app.listenOptionPickIndex >= 0 && app.listenOptionPickIndex < 4 && app.vocabulary) {
        while (app.editQuestion.optionItems.size() < 4) app.editQuestion.optionItems.push_back({});
        app.insertSelectedTokens("listen:" + std::to_string(app.listenOptionPickIndex),
                                 app.pickerSelected,
                                 app.editQuestion.optionItems[app.listenOptionPickIndex],
                                 app.questionOptions[app.listenOptionPickIndex],
                                 sizeof(app.questionOptions[app.listenOptionPickIndex]), true);
        app.questionDirty = true;
      }
      app.pickerForListenOption = false;
    } else if (app.pickerForListenAudio) {
      if (!app.pickerSelected.empty() && app.vocabulary) {
        for (const auto& entry : app.vocabulary->entries) {
          if (entry.id != app.pickerSelected.front()) continue;
          if (entry.audio.empty()) {
            app.showToast("该词汇没有音频，已保持原音频");
          } else {
            app.editQuestion.audio = entry.audio;
            app.editQuestion.audioDuration = entry.audioDuration;
            app.editQuestion.audioStart = entry.audioStart;
            app.editQuestion.audioEnd = entry.audioEnd;
            app.editQuestion.audioSource = "vocab";
          }
          break;
        }
      }
      app.pickerForListenAudio = false;
    } else if (app.pickerForTypePrompt) {
      app.insertSelectedTokens("type:prompt", app.pickerSelected,
                               app.editQuestion.promptItems, app.arrangePromptInput,
                               sizeof(app.arrangePromptInput), false);
      app.questionDirty = true;
      app.pickerForTypePrompt = false;
    } else if (app.pickerForBlocks) {
      int skipped = 0;
      for (const auto& id : app.pickerSelected) {
        bool exists = false;
        for (const auto& block : app.editQuestion.blocks) {
          if (!block.vocabId.empty() && block.vocabId == id) { exists = true; break; }
        }
        if (exists) { skipped++; continue; }
        if (!app.vocabulary) continue;
        for (const auto& entry : app.vocabulary->entries) {
          if (entry.id == id) {
            std::string text = displayName(entry, app.vocabulary->entries);
            if (entry.type == "image") {
              text = entry.codes.empty() ? std::string() : entry.codes.front();
              if (text.empty() && !entry.meanings.empty()) text = entry.meanings.front();
              if (text.empty()) text = "〔图片〕";
            }
            app.editQuestion.blocks.push_back({Store::newUuid(), text, false, id});
            break;
          }
        }
      }
      if (skipped > 0) app.showToast("已跳过重复词汇块");
      app.questionDirty = true;
      app.pickerForBlocks = false;
    } else if (app.pickerForQuestion) {
      app.insertSelectedTokens("sentence", app.pickerSelected, app.sentenceTokenItems,
                               app.sentenceTokenMirror, sizeof(app.sentenceTokenMirror), false);
      app.syncSentenceFromTokenItems();
      app.questionDirty = true;
    } else {
      app.editEntry.parts = app.pickerSelected;
      app.editDirty = true;
    }
    app.pickerOpen = false;
    app.pickerForBlocks = false;
    app.pickerForTypePrompt = false;
    app.pickerForListenAudio = false;
    app.pickerForListenOption = false;
    open = false;
  }
  ImGui::End();
  app.pickerOpen = open;
}

void renderLexiconDuplicateModal(App& app) {
  if (!app.lexiconDuplicatePrompt) return;
  ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 760) * 0.5f,
                                 (ImGui::GetIO().DisplaySize.y - 420) * 0.5f),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(760, 420), ImGuiCond_Always);
  bool open = true;
  if (!ImGui::Begin("文件内重复词（逐词选择）##lexicon_duplicate", &open,
                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::End();
    if (!open) app.lexiconDuplicatePrompt = false;
    return;
  }
  ImGui::TextWrapped("检测到 %zu 组文件内重复词。请逐词选择处理方式；取消不写入任何数据。",
                     app.pendingDuplicateGroupList.size());
  ImGui::Spacing();
  for (const auto& group : app.pendingDuplicateGroupList) {
    ImGui::PushID(group.key.c_str());
    bool merge = app.pendingDuplicateChoices[group.key] == LexiconDuplicateChoice::Merge;
    ImGui::TextUnformatted(group.text.c_str());
    ImGui::SameLine(220);
    ImGui::TextDisabled("%d 条记录", group.rows);
    ImGui::SameLine(360);
    if (ImGui::RadioButton("合并释义", merge)) {
      app.pendingDuplicateChoices[group.key] = LexiconDuplicateChoice::Merge;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("保留第一条", !merge)) {
      app.pendingDuplicateChoices[group.key] = LexiconDuplicateChoice::KeepFirst;
    }
    ImGui::PopID();
  }
  ImGui::Spacing();
  if (ImGui::Button("全部合并", ImVec2(100, 30))) {
    for (const auto& group : app.pendingDuplicateGroupList) {
      app.pendingDuplicateChoices[group.key] = LexiconDuplicateChoice::Merge;
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("全部保留", ImVec2(100, 30))) {
    for (const auto& group : app.pendingDuplicateGroupList) {
      app.pendingDuplicateChoices[group.key] = LexiconDuplicateChoice::KeepFirst;
    }
  }
  ImGui::Spacing();
  if (ImGui::Button("开始导入", ImVec2(130, 36))) {
    auto choices = app.pendingDuplicateChoices;
    app.lexiconDuplicatePrompt = false;
    app.runLexiconImport(app.pendingLexiconFile, app.pendingLexiconMode, &choices);
  }
  ImGui::SameLine();
  if (ImGui::Button("取消", ImVec2(100, 36))) {
    app.lexiconDuplicatePrompt = false;
  }
  ImGui::End();
  if (!open) app.lexiconDuplicatePrompt = false;
}

void renderImages(App& app) {
  if (ImGui::Button("← 资源", ImVec2(100, 30))) app.screen = App::Screen::Resources;
  ImGui::SameLine();
  app.ensureCourseImagesLoaded();
  ImageStore* store = app.courseImageScope ? app.courseImageStore.get()
                                           : app.imageStore.get();
  const std::string scopeName = app.courseImageScope
      ? (app.project.name + " / 课程题目图片")
      : (app.project.name + " / 词汇图片（全局）");
  ImGui::TextDisabled("%s", scopeName.c_str());
  ImGui::Spacing();
  if (!app.courseImageScope) app.ensureVocabularyLoaded();
  std::map<std::string, std::vector<std::string>> references;
  if (app.courseImageScope) {
    if (Course* course = app.selectedCourse()) {
      for (const auto& question : course->questions) {
        if (!question.image.empty()) {
          references[question.image].push_back(question.name + " · 题目图");
        }
        for (const auto& group : question.optionItems) {
          for (const auto& item : group) {
            if (!item.image.empty()) references[item.image].push_back(question.name);
          }
        }
      }
    }
  } else if (app.vocabulary) {
    for (const auto& entry : app.vocabulary->entries) {
      if (entry.type == "image" && !entry.image.empty()) {
        references[entry.image].push_back(displayName(entry, app.vocabulary->entries));
      }
    }
  }
  std::vector<fs::path> unregistered;
  std::size_t registeredCount = 0;
  if (store) {
    registeredCount = store->images.size();
    unregistered = store->unregisteredFiles();
  }
  const std::size_t total = registeredCount + unregistered.size();
  pageTitle("IMAGES", app.courseImageScope ? "课程题目图片" : "词汇图片",
            std::to_string(total) + (app.courseImageScope ? " 张题目图片（仅本课程）"
                                                           : " 张词汇图片（项目全局）"));
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 190;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("＋ 导入图片", ImVec2(160, 34))) {
    app.imageBrowserForEditor = false;
    app.openBrowser(App::BrowserMode::ImportImage);
  }
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##image_search", "搜索编码 / 名称 / 文件名",
                           app.imageSearch, sizeof(app.imageSearch));
  ImGui::Spacing();

  std::string query = app.imageSearch;
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  auto matches = [&](const std::string& name, const std::string& file, const std::string& code) {
    if (query.empty()) return true;
    auto lower = [](std::string value) {
      std::transform(value.begin(), value.end(), value.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return value;
    };
    return lower(name).find(query) != std::string::npos ||
           lower(file).find(query) != std::string::npos ||
           lower(code).find(query) != std::string::npos;
  };

  struct Row {
    std::string id;
    std::string name;
    std::string file;
    std::string code;
    fs::path path;
    int width = 0;
    int height = 0;
    bool registered = false;
  };
  std::vector<Row> rows;
  if (store) {
    for (const auto& image : store->images) {
      if (!matches(image.name, image.file, image.code)) continue;
      rows.push_back({image.id, image.name, image.file, image.code,
                      store->imagePath(image), image.width, image.height, true});
    }
  }
  for (const auto& file : unregistered) {
    fs::path relative = file.lexically_relative(app.currentProjectDirectory());
    std::string relativeText = relative.generic_string();
    std::string name = utf8(file.filename());
    if (!matches(name, relativeText, "")) continue;
    int width = 0;
    int height = 0;
    loadImageSize(file, width, height);
    rows.push_back({"", name, relativeText, "", file, width, height, false});
  }
  if (rows.empty()) {
    ImGui::Dummy(ImVec2(0, 40));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 120);
    ImGui::TextDisabled("还没有图片，点击右上角导入。");
    return;
  }
  for (const auto& row : rows) {
    ImGui::PushID((row.id.empty() ? row.file : row.id).c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##image_row", ImVec2(0, 112), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(10, 10));
    SDL_Texture* texture = textureForImage(app.renderer, row.path, app.imageTextures);
    if (texture) {
      ImGui::Image((ImTextureID)(intptr_t)texture, ImVec2(64, 64));
    } else {
      ImGui::Dummy(ImVec2(64, 64));
      ImGui::SetCursorPos(ImVec2(16, 30));
      ImGui::TextDisabled("?");
    }
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(row.name.c_str());
    ImGui::TextDisabled("%s · %dx%d", row.file.c_str(), row.width, row.height);
    ImGui::TextDisabled("编码：%s", row.code.empty() ? "未设置" : row.code.c_str());
    const auto refIt = references.find(row.file);
    if (refIt != references.end() && !refIt->second.empty()) {
      std::string names;
      for (const auto& name : refIt->second) {
        if (!names.empty()) names += "、";
        names += name;
      }
      ImGui::TextColored(ImVec4(0.75f, 0.35f, 0.2f, 1.0f),
                         app.courseImageScope ? "被本课程 %zu 个选项引用：%s"
                                              : "被 %zu 个词汇引用：%s",
                         refIt->second.size(), names.c_str());
    } else {
      ImGui::TextDisabled("未被引用");
    }
    ImGui::EndGroup();
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - 48, 12));
    if (ImGui::Button("⋯", ImVec2(30, 26))) ImGui::OpenPopup("##image_menu");
    if (ImGui::BeginPopup("##image_menu")) {
      if (ImGui::MenuItem("设置编码")) {
        if (row.registered) app.openImageCode(row.id, row.file);
        else app.openImageCode("", row.file);
      }
      ImGui::Separator();
      if (ImGui::MenuItem("删除")) {
        const auto refs = references.find(row.file);
        if (refs != references.end() && !refs->second.empty()) {
          app.showToast("被 " + std::to_string(refs->second.size()) +
                        (app.courseImageScope ? " 个选项引用，请先移除引用"
                                               : " 个词汇引用，请先移除引用"));
        } else {
          app.openModalConfirm(App::ModalKind::ConfirmImage, "删除图片",
                               "确定删除「" + row.name + "」吗？", row.id, row.file);
        }
      }
      ImGui::EndPopup();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

void renderImageModals(App& app) {
  if (app.imageCodeOpen) {
    ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 620) * 0.5f,
                                   (ImGui::GetIO().DisplaySize.y - 500) * 0.5f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(620, 500), ImGuiCond_Always);
    bool open = app.imageCodeOpen;
    if (ImGui::Begin("设置图片编码##image_code", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
      fs::path previewPath = app.imageCodeFile.empty()
                                 ? fs::path()
                                 : (app.currentProjectDirectory() / pathFromUtf8(app.imageCodeFile));
      SDL_Texture* texture = textureForImage(app.renderer, previewPath, app.imageTextures);
      if (texture) ImGui::Image((ImTextureID)(intptr_t)texture, ImVec2(260, 180));
      else ImGui::TextDisabled("无预览");
      ImGui::TextDisabled("%s", app.imageCodeFile.c_str());
      ImGui::TextUnformatted("编码");
      ImGui::SetNextItemWidth(-1);
      ImGui::InputText("##image_code_input", app.imageCodeInput, sizeof(app.imageCodeInput));
      if (ImGui::Button("取消", ImVec2(110, 34))) { app.imageCodeOpen = false; open = false; }
      ImGui::SameLine();
      if (ImGui::Button("保存", ImVec2(120, 34))) {
        if (app.imageCodeCourse) app.ensureCourseImagesLoaded();
        else app.ensureImagesLoaded();
        ImageStore* store = app.imageCodeCourse ? app.courseImageStore.get()
                                                : app.imageStore.get();
        if (store) {
          if (app.imageCodeId.empty()) {
            ImageEntry* registered = store->registerFile(
                app.currentProjectDirectory() / pathFromUtf8(app.imageCodeFile));
            if (registered) store->setCode(registered->id, app.imageCodeInput);
          } else {
            store->setCode(app.imageCodeId, app.imageCodeInput);
          }
        }
        app.imageCodeOpen = false;
        open = false;
        app.showToast("图片编码已保存");
      }
    }
    ImGui::End();
    app.imageCodeOpen = open;
  }

  if (app.cropOpen) {
    ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 760) * 0.5f,
                                   (ImGui::GetIO().DisplaySize.y - 650) * 0.5f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(760, 650), ImGuiCond_Always);
    bool open = app.cropOpen;
    if (ImGui::Begin("裁剪图片##crop", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
      if (app.cropTexture && app.cropSurface) {
        const float scale = std::min(680.0f / app.cropSurface->w, 480.0f / app.cropSurface->h);
        const ImVec2 size(app.cropSurface->w * scale, app.cropSurface->h * scale);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Image((ImTextureID)(intptr_t)app.cropTexture, size);
        ImGui::SetCursorScreenPos(origin);
        ImGui::InvisibleButton("##crop_area", size);
        const float minW = 32.0f / app.cropSurface->w;
        const float minH = 32.0f / app.cropSurface->h;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        auto near = [&](float nx, float ny) {
          return std::abs(mouse.x - (origin.x + nx * size.x)) < 12.0f &&
                 std::abs(mouse.y - (origin.y + ny * size.y)) < 12.0f;
        };
        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
          const float left = app.cropX;
          const float top = app.cropY;
          const float right = left + app.cropW;
          const float bottom = top + app.cropH;
          if (near(left, top)) app.cropDragMode = 2;
          else if (near(right, top)) app.cropDragMode = 3;
          else if (near(left, bottom)) app.cropDragMode = 4;
          else if (near(right, bottom)) app.cropDragMode = 5;
          else if (std::abs(mouse.x - (origin.x + left * size.x)) < 10.0f) app.cropDragMode = 8;
          else if (std::abs(mouse.x - (origin.x + right * size.x)) < 10.0f) app.cropDragMode = 9;
          else if (std::abs(mouse.y - (origin.y + top * size.y)) < 10.0f) app.cropDragMode = 6;
          else if (std::abs(mouse.y - (origin.y + bottom * size.y)) < 10.0f) app.cropDragMode = 7;
          else if (mouse.x > origin.x + left * size.x && mouse.x < origin.x + right * size.x &&
                   mouse.y > origin.y + top * size.y && mouse.y < origin.y + bottom * size.y) {
            app.cropDragMode = 1;
          }
        }
        if (app.cropDragMode != 0 && ImGui::IsItemActive() &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
          const ImVec2 delta = ImGui::GetIO().MouseDelta;
          float left = app.cropX;
          float top = app.cropY;
          float right = left + app.cropW;
          float bottom = top + app.cropH;
          const float dx = delta.x / size.x;
          const float dy = delta.y / size.y;
          if (app.cropDragMode == 1) {
            left = std::clamp(left + dx, 0.0f, 1.0f - app.cropW);
            top = std::clamp(top + dy, 0.0f, 1.0f - app.cropH);
            right = left + app.cropW;
            bottom = top + app.cropH;
          } else {
            if (app.cropDragMode == 2 || app.cropDragMode == 4 || app.cropDragMode == 8) left += dx;
            if (app.cropDragMode == 3 || app.cropDragMode == 5 || app.cropDragMode == 9) right += dx;
            if (app.cropDragMode == 2 || app.cropDragMode == 3 || app.cropDragMode == 6) top += dy;
            if (app.cropDragMode == 4 || app.cropDragMode == 5 || app.cropDragMode == 7) bottom += dy;
            left = std::clamp(left, 0.0f, 1.0f - minW);
            top = std::clamp(top, 0.0f, 1.0f - minH);
            right = std::clamp(right, left + minW, 1.0f);
            bottom = std::clamp(bottom, top + minH, 1.0f);
          }
          app.cropX = left;
          app.cropY = top;
          app.cropW = right - left;
          app.cropH = bottom - top;
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) app.cropDragMode = 0;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 a(origin.x + app.cropX * size.x, origin.y + app.cropY * size.y);
        const ImVec2 b(a.x + app.cropW * size.x, a.y + app.cropH * size.y);
        draw->AddRectFilled(origin, ImVec2(origin.x + size.x, a.y), IM_COL32(0, 0, 0, 130));
        draw->AddRectFilled(ImVec2(origin.x, b.y), ImVec2(origin.x + size.x, origin.y + size.y),
                            IM_COL32(0, 0, 0, 130));
        draw->AddRectFilled(ImVec2(origin.x, a.y), ImVec2(a.x, b.y), IM_COL32(0, 0, 0, 130));
        draw->AddRectFilled(ImVec2(b.x, a.y), ImVec2(origin.x + size.x, b.y),
                            IM_COL32(0, 0, 0, 130));
        draw->AddRect(a, b, IM_COL32(47, 111, 237, 255), 0, 0, 2.0f);
        draw->AddCircleFilled(a, 6, IM_COL32(47, 111, 237, 255));
        draw->AddCircleFilled(ImVec2(b.x, a.y), 6, IM_COL32(47, 111, 237, 255));
        draw->AddCircleFilled(ImVec2(a.x, b.y), 6, IM_COL32(47, 111, 237, 255));
        draw->AddCircleFilled(b, 6, IM_COL32(47, 111, 237, 255));
      }
      ImGui::Spacing();
      if (ImGui::Button("取消", ImVec2(110, 34))) { app.closeCrop(); open = false; }
      ImGui::SameLine();
      if (ImGui::Button("完成裁剪", ImVec2(130, 34))) app.applyCrop();
    }
    ImGui::End();
    app.cropOpen = open;
  }

  if (app.drawPresetOpen) {
    ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 460) * 0.5f,
                                   (ImGui::GetIO().DisplaySize.y - 320) * 0.5f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(460, 320), ImGuiCond_Always);
    bool open = app.drawPresetOpen;
    if (ImGui::Begin("手绘预设##draw_preset", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
      ImGui::TextDisabled("画布像素尺寸（32–4096）");
      ImGui::SetNextItemWidth(-1);
      ImGui::InputInt("##draw_width", &app.drawPresetWidth);
      ImGui::SetNextItemWidth(-1);
      ImGui::InputInt("##draw_height", &app.drawPresetHeight);
      app.drawPresetWidth = std::clamp(app.drawPresetWidth, 32, 4096);
      app.drawPresetHeight = std::clamp(app.drawPresetHeight, 32, 4096);
      if (ImGui::Button("取消", ImVec2(110, 34))) { app.drawPresetOpen = false; open = false; }
      ImGui::SameLine();
      if (ImGui::Button("开始绘制", ImVec2(130, 34))) app.startDrawing();
    }
    ImGui::End();
    app.drawPresetOpen = open;
  }

  if (app.drawOpen) {
    ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 760) * 0.5f,
                                   (ImGui::GetIO().DisplaySize.y - 720) * 0.5f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(760, 720), ImGuiCond_Always);
    bool open = app.drawOpen;
    if (ImGui::Begin("手绘文字##draw", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
      if (app.drawCanvas.surface) {
        if (!app.drawCanvas.texture) {
          app.drawCanvas.texture = SDL_CreateTextureFromSurface(app.renderer, app.drawCanvas.surface);
        }
        const float scale = std::min(680.0f / app.drawCanvas.width, 430.0f / app.drawCanvas.height);
        const ImVec2 size(app.drawCanvas.width * scale, app.drawCanvas.height * scale);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        if (app.drawCanvas.texture) ImGui::Image((ImTextureID)(intptr_t)app.drawCanvas.texture, size);
        else ImGui::Dummy(size);
        ImGui::GetWindowDrawList()->AddRect(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                                            IM_COL32(150, 160, 175, 220), 0, 0, 1.0f);
        ImGui::SetCursorScreenPos(origin);
        ImGui::InvisibleButton("##draw_area", size);
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
          app.drawCanvas.redo.clear();
          app.drawCanvas.active = DrawStroke{};
          app.drawCanvas.active.eraser = app.drawEraser;
          app.drawCanvas.active.width = app.drawWidth;
          app.drawCanvas.active.points.push_back(
              ImVec2((mouse.x - origin.x) / scale, (mouse.y - origin.y) / scale));
          app.drawCanvas.drawing = true;
          canvasDot(app.drawCanvas.surface, app.drawCanvas.active.points[0].x,
                    app.drawCanvas.active.points[0].y,
                    std::max(1.0f, app.drawWidth * 0.5f), app.drawEraser);
        } else if (app.drawCanvas.drawing && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
          const ImVec2 point((mouse.x - origin.x) / scale, (mouse.y - origin.y) / scale);
          if (!app.drawCanvas.active.points.empty()) {
            canvasLine(app.drawCanvas.surface, app.drawCanvas.active.points.back(), point,
                       app.drawWidth, app.drawEraser);
          }
          app.drawCanvas.active.points.push_back(point);
        }
        if (app.drawCanvas.drawing && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
          app.drawCanvas.drawing = false;
          if (!app.drawCanvas.active.points.empty()) {
            app.drawCanvas.strokes.push_back(app.drawCanvas.active);
            app.drawCanvas.active = DrawStroke{};
          }
          if (app.drawCanvas.texture) {
            SDL_DestroyTexture(app.drawCanvas.texture);
            app.drawCanvas.texture = nullptr;
          }
        }
      }
      ImGui::Spacing();
      if (ImGui::Button("画笔", ImVec2(80, 30))) app.drawEraser = false;
      ImGui::SameLine();
      if (ImGui::Button("橡皮", ImVec2(80, 30))) app.drawEraser = true;
      ImGui::SameLine();
      ImGui::TextDisabled(app.drawEraser ? "当前：橡皮" : "当前：画笔");
      ImGui::SetNextItemWidth(180);
      ImGui::SliderFloat("线宽##draw_width", &app.drawWidth, 1.0f, 32.0f, "%.0f px");
      ImGui::SameLine();
      if (ImGui::Button("清空", ImVec2(80, 30))) {
        app.drawCanvas.strokes.clear();
        app.drawCanvas.redo.clear();
        canvasClear(app.drawCanvas);
      }
      ImGui::SameLine();
      if (ImGui::Button("撤销", ImVec2(80, 30))) canvasUndo(app.drawCanvas);
      ImGui::SameLine();
      if (ImGui::Button("重做", ImVec2(80, 30))) canvasRedo(app.drawCanvas);
      ImGui::SameLine();
      if (ImGui::Button("保存", ImVec2(100, 30))) app.saveDrawing();
      ImGui::SameLine();
      if (ImGui::Button("取消", ImVec2(80, 30))) { app.closeDrawing(); open = false; }
    }
    ImGui::End();
    app.drawOpen = open;
  }
}
void renderAudios(App& app) {
  if (ImGui::Button(app.courseAudioScope ? "← 课程资源" : "← 项目资源", ImVec2(120, 30))) {
    app.screen = App::Screen::Resources;
  }
  ImGui::SameLine();
  Course* scopeCourse = app.courseAudioScope ? app.selectedCourse() : nullptr;
  ImGui::TextDisabled("%s / %s", app.project.name.c_str(),
                      app.courseAudioScope
                          ? (scopeCourse ? scopeCourse->name.c_str() : "课程音频")
                          : "词汇音频（全局）");
  ImGui::Spacing();
  if (app.courseAudioScope) app.ensureCourseAudioLoaded();
  else app.ensureAudioLoaded();
  app.ensureVocabularyLoaded();
  AudioStore* store = app.courseAudioScope ? app.courseAudioStore.get()
                                           : app.audioStore.get();
  std::map<std::string, std::vector<std::string>> references;
  std::map<std::string, std::vector<std::string>> questionReferences;
  if (app.courseAudioScope) {
    if (scopeCourse) {
      for (const auto& question : scopeCourse->questions) {
        if (question.audio.empty()) continue;
        questionReferences[question.audio].push_back(
            question.sentence.empty() ? question.name : question.sentence);
      }
    }
  } else if (app.vocabulary) {
    for (const auto& entry : app.vocabulary->entries) {
      if (!entry.audio.empty()) references[entry.audio].push_back(displayName(entry, app.vocabulary->entries));
    }
  }
  std::vector<fs::path> unregistered;
  std::size_t registeredCount = 0;
  if (store) {
    registeredCount = store->audios.size();
    unregistered = store->unregisteredFiles();
  }
  const std::size_t total = registeredCount + unregistered.size();
  pageTitle("AUDIOS", app.courseAudioScope ? "课程题目音频" : "词汇音频（全局）",
            std::to_string(total) + " 段音频（登记 + 未登记）");
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 190;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("＋ 导入音频", ImVec2(160, 34))) {
    app.audioBrowserForEditor = false;
    app.openBrowser(App::BrowserMode::ImportAudio);
  }
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##audio_search", "搜索编码 / 名称 / 文件名",
                           app.audioSearch, sizeof(app.audioSearch));
  ImGui::Spacing();

  std::string query = app.audioSearch;
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  auto matches = [&](const std::string& name, const std::string& file, const std::string& code) {
    if (query.empty()) return true;
    auto lower = [](std::string value) {
      std::transform(value.begin(), value.end(), value.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return value;
    };
    return lower(name).find(query) != std::string::npos ||
           lower(file).find(query) != std::string::npos ||
           lower(code).find(query) != std::string::npos;
  };

  struct Row {
    std::string id;
    std::string name;
    std::string file;
    std::string code;
    fs::path path;
    int duration = 0;
    bool registered = false;
  };
  std::vector<Row> rows;
  if (store) {
    for (const auto& audio : store->audios) {
      if (!matches(audio.name, audio.file, audio.code)) continue;
      rows.push_back({audio.id, audio.name, audio.file, audio.code,
                      store->audioPath(audio), audio.duration, true});
    }
  }
  for (const auto& file : unregistered) {
    fs::path relative = file.lexically_relative(app.currentProjectDirectory());
    std::string relativeText = relative.generic_string();
    std::string name = utf8(file.filename());
    if (!matches(name, relativeText, "")) continue;
    int duration = 0;
    loadAudioDuration(file, duration);
    rows.push_back({"", name, relativeText, "", file, duration, false});
  }
  if (rows.empty()) {
    ImGui::Dummy(ImVec2(0, 40));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 120);
    ImGui::TextDisabled("还没有音频，点击右上角导入。");
    return;
  }
  for (const auto& row : rows) {
    ImGui::PushID((row.id.empty() ? row.file : row.id).c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##audio_row", ImVec2(0, 112), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(14, 14));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_CheckMark]);
    ImGui::TextUnformatted("♪");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(row.name.c_str());
    std::error_code ec;
    const auto size = fs::exists(row.path) ? fs::file_size(row.path, ec) : 0;
    ImGui::TextDisabled("%s · %s · %llu bytes", row.file.c_str(),
                        formatDuration(row.duration).c_str(),
                        static_cast<unsigned long long>(size));
    ImGui::TextDisabled("编码：%s", row.code.empty() ? "未设置" : row.code.c_str());
    const auto refIt = references.find(row.file);
    const auto questionIt = questionReferences.find(row.file);
    const std::size_t vocabCount = refIt == references.end() ? 0 : refIt->second.size();
    const std::size_t questionCount = questionIt == questionReferences.end() ? 0 : questionIt->second.size();
    if (vocabCount == 0 && questionCount == 0) {
      ImGui::TextDisabled("未被引用");
    } else {
      std::string names;
      if (refIt != references.end()) {
        for (const auto& name : refIt->second) {
          if (!names.empty()) names += "、";
          names += name;
        }
      }
      if (questionIt != questionReferences.end()) {
        for (const auto& name : questionIt->second) {
          if (!names.empty()) names += "、";
          names += name;
        }
      }
      if (app.courseAudioScope) {
        ImGui::TextColored(ImVec4(0.75f, 0.35f, 0.2f, 1.0f),
                           "被本课程 %zu 道题目引用：%s", questionCount, names.c_str());
      } else {
        ImGui::TextColored(ImVec4(0.75f, 0.35f, 0.2f, 1.0f),
                           "被 %zu 个词汇引用：%s", vocabCount, names.c_str());
      }
    }
    ImGui::EndGroup();
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - 150, 12));
    if (ImGui::Button("播放", ImVec2(80, 28))) {
      app.playAudioFile(row.file, 0, row.duration);
    }
    ImGui::SameLine();
    if (ImGui::Button("⋯", ImVec2(30, 26))) ImGui::OpenPopup("##audio_menu");
    if (ImGui::BeginPopup("##audio_menu")) {
      if (ImGui::MenuItem("设置编码")) {
        if (row.registered) app.openAudioCode(row.id, row.file);
        else app.openAudioCode("", row.file);
      }
      ImGui::Separator();
      if (ImGui::MenuItem("删除")) {
        const auto refs = references.find(row.file);
        const auto questionRefs = questionReferences.find(row.file);
        const std::size_t vocabCount = refs == references.end() ? 0 : refs->second.size();
        const std::size_t questionCount = questionRefs == questionReferences.end() ? 0 : questionRefs->second.size();
        if (vocabCount > 0 || questionCount > 0) {
          app.showToast("被 " + std::to_string(vocabCount) + " 个词汇、" +
                        std::to_string(questionCount) + " 道题目引用，请先移除引用");
        } else {
          app.openModalConfirm(App::ModalKind::ConfirmAudio, "删除音频",
                               "确定删除「" + row.name + "」吗？", row.id, row.file);
        }
      }
      ImGui::EndPopup();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

void renderAudioModals(App& app) {
  if (!app.audioCodeOpen) return;
  ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 620) * 0.5f,
                                 (ImGui::GetIO().DisplaySize.y - 420) * 0.5f),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(620, 420), ImGuiCond_Always);
  bool open = app.audioCodeOpen;
  if (ImGui::Begin("设置音频编码##audio_code", &open,
                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
    fs::path path = app.audioCodeFile.empty()
                        ? fs::path()
                        : (app.currentProjectDirectory() / pathFromUtf8(app.audioCodeFile));
    int duration = 0;
    loadAudioDuration(path, duration);
    ImGui::TextDisabled("%s", app.audioCodeFile.c_str());
    ImGui::Text("时长：%s", formatDuration(duration).c_str());
    std::error_code ec;
    if (fs::exists(path)) {
      ImGui::Text("大小：%llu bytes", static_cast<unsigned long long>(fs::file_size(path, ec)));
    }
    ImGui::TextUnformatted("编码");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##audio_code_input", app.audioCodeInput, sizeof(app.audioCodeInput));
    if (ImGui::Button("取消", ImVec2(110, 34))) { app.audioCodeOpen = false; open = false; }
    ImGui::SameLine();
    if (ImGui::Button("保存", ImVec2(120, 34))) {
      if (app.courseAudioScope) app.ensureCourseAudioLoaded();
      else app.ensureAudioLoaded();
      AudioStore* store = app.courseAudioScope ? app.courseAudioStore.get()
                                               : app.audioStore.get();
      if (store) {
        if (app.audioCodeId.empty()) {
          AudioEntry* registered = store->registerFile(
              app.currentProjectDirectory() / pathFromUtf8(app.audioCodeFile));
          if (registered) store->setCode(registered->id, app.audioCodeInput);
        } else {
          store->setCode(app.audioCodeId, app.audioCodeInput);
        }
      }
      app.audioCodeOpen = false;
      open = false;
      app.showToast("音频编码已保存");
    }
  }
  ImGui::End();
  app.audioCodeOpen = open;
}
void renderPos(App& app) {
  if (ImGui::Button("← 资源", ImVec2(100, 30))) app.screen = App::Screen::Resources;
  ImGui::SameLine();
  ImGui::TextDisabled("%s / 词性", app.project.name.c_str());
  ImGui::Spacing();
  app.ensurePosLoaded();
  const std::size_t count = app.posStore ? app.posStore->entries.size() : 0;
  pageTitle("PARTS OF SPEECH", "词性管理", std::to_string(count) + " 个词性 · 名称、描述与编码");
  ImGui::SameLine();
  const float right = ImGui::GetWindowWidth() - 170;
  if (right > 0) ImGui::SetCursorPosX(right);
  if (ImGui::Button("＋ 新建词性", ImVec2(150, 34))) app.openPosEditor("");
  ImGui::Spacing();
  if (!app.posStore || app.posStore->entries.empty()) {
    ImGui::Dummy(ImVec2(0, 40));
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 90);
    ImGui::TextDisabled("还没有词性");
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() * 0.5f - 150);
    ImGui::TextDisabled("点击右上角“新建词性”添加名词、动词等。");
    return;
  }
  for (const auto& entry : app.posStore->entries) {
    ImGui::PushID(entry.id.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyle().Colors[ImGuiCol_ChildBg]);
    ImGui::BeginChild("##pos_row", ImVec2(0, 74), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(0, 0));
    if (ImGui::InvisibleButton("##pos_click", ImVec2(ImGui::GetWindowWidth() - 60, 74))) {
      app.openPosEditor(entry.id);
    }
    ImGui::SetCursorPos(ImVec2(12, 9));
    ImGui::TextUnformatted(entry.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", entry.code.empty() ? "未设置编码" : entry.code.c_str());
    ImGui::SetCursorPosX(12);
    ImGui::TextDisabled("%s", entry.description.empty() ? "无描述" : entry.description.c_str());
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - 80, 9));
    if (ImGui::Button("⋯", ImVec2(30, 26))) ImGui::OpenPopup("##pos_menu");
    if (ImGui::BeginPopup("##pos_menu")) {
      if (ImGui::MenuItem("编辑")) app.openPosEditor(entry.id);
      ImGui::Separator();
      if (ImGui::MenuItem("删除")) {
        app.openModalConfirm(App::ModalKind::ConfirmPos, "删除词性",
                             "确定删除「" + entry.name + "」吗？", entry.id);
      }
      ImGui::EndPopup();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Spacing();
  }
}

void renderPosEditor(App& app) {
  if (!app.posEditorOpen) return;
  ImGui::SetNextWindowPos(ImVec2((ImGui::GetIO().DisplaySize.x - 620) * 0.5f,
                                 (ImGui::GetIO().DisplaySize.y - 540) * 0.5f),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(620, 540), ImGuiCond_Always);
  bool open = app.posEditorOpen;
  if (ImGui::Begin(app.posEditId.empty() ? "新建词性##pos_editor" : "编辑词性##pos_editor", &open,
                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
    ImGui::TextDisabled("名称必填；描述和编码可空。");
    ImGui::TextUnformatted("名称");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##pos_name", app.posNameInput, sizeof(app.posNameInput));
    ImGui::TextUnformatted("描述");
    ImGui::InputTextMultiline("##pos_description", app.posDescriptionInput,
                              sizeof(app.posDescriptionInput), ImVec2(-1, 150));
    ImGui::TextUnformatted("编码");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##pos_code", app.posCodeInput, sizeof(app.posCodeInput));
    ImGui::Spacing();
    if (ImGui::Button("取消", ImVec2(110, 34))) {
      app.posEditorOpen = false;
      open = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("保存", ImVec2(120, 34))) app.savePosEditor();
  }
  ImGui::End();
  app.posEditorOpen = open;
}
}  // namespace

int main(int argc, char** argv) {
  std::string dataDirArg;
  std::string smokeDir;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--data-dir" && i + 1 < argc) dataDirArg = argv[++i];
    else if (arg == "--smoke" && i + 1 < argc) smokeDir = argv[++i];
  }
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) {
    SDL_Log("SDL_Init failed: %s", SDL_GetError());
    return 1;
  }
  TTF_Init();
  IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG | IMG_INIT_WEBP);
  Mix_Init(MIX_INIT_MP3 | MIX_INIT_OGG | MIX_INIT_FLAC);
  Mix_OpenAudio(44100, MIX_DEFAULT_FORMAT, 2, 2048);
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
  SDL_Window* window = SDL_CreateWindow("Nostongue Forge", SDL_WINDOWPOS_CENTERED,
                                        SDL_WINDOWPOS_CENTERED, kWindowWidth, kWindowHeight,
                                        SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (!window) {
    SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError());
    SDL_Quit();
    return 1;
  }
  SDL_SetWindowMinimumSize(window, 980, 640);
  Uint32 rendererFlags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC;
  if (!smokeDir.empty()) rendererFlags = SDL_RENDERER_SOFTWARE;
  SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, rendererFlags);
  if (!renderer) {
    SDL_Log("accelerated renderer unavailable, falling back: %s", SDL_GetError());
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  }
  if (!renderer) {
    SDL_Log("SDL_CreateRenderer failed: %s", SDL_GetError());
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 1;
  }
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.IniFilename = nullptr;
  ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer2_Init(renderer);
  App app;
  app.window = window;
  app.renderer = renderer;
  loadFont(app);
  fs::path dataRoot;
  if (!dataDirArg.empty()) dataRoot = fs::absolute(pathFromUtf8(dataDirArg));
  else {
    dataRoot = Store::defaultDataRoot();
    if (dataRoot.empty()) {
      char* pref = SDL_GetPrefPath("NostongueForge", "NostongueForge");
      if (pref) {
        dataRoot = pathFromUtf8(pref) / "projects";
        SDL_free(pref);
      }
    }
  }
  if (dataRoot.empty()) {
    SDL_Log("No usable data directory");
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    Mix_CloseAudio();
    Mix_Quit();
    IMG_Quit();
    TTF_Quit();
    SDL_Quit();
    return 1;
  }
  app.store = std::make_unique<Store>(dataRoot);
  app.store->loadTheme(app.dark);
  applyStyle(app);
  app.refreshProjects();
  int result = 0;
  if (!smokeDir.empty()) {
    result = runSmoke(app, fs::absolute(pathFromUtf8(smokeDir)));
  } else {
    while (app.running) {
      handleEvents(app);
      renderFrame(app);
      SDL_Delay(16);
    }
  }
  ImGui_ImplSDLRenderer2_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  Mix_CloseAudio();
  Mix_Quit();
  IMG_Quit();
  TTF_Quit();
  SDL_Quit();
  return result;
}
