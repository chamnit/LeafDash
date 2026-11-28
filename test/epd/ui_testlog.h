#pragma once
#include <vector>
#include <string>
struct Box { int x, y, w, h; std::string s; };
extern std::vector<Box> g_boxes;
inline void logBox(int x, int y, int w, int h, const char* s) { g_boxes.push_back({x, y, w, h, s}); }
