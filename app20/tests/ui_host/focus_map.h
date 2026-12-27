// app20/tests/ui_host/focus_map.h -- [DPAD-0] the controller navigation map of one screen (test tooling, no product code).
//
//   ui_host --headless --state NAME --size WxH --focus-map PREFIX
//
// writes PREFIX.json (the focus graph), PREFIX.plain.png (the screen with its starting focus) and PREFIX.map.png (the same
// screen with every focusable item numbered and every D-pad edge drawn as an arrow). The walk is a robot: it starts on the
// focus the board gives, presses an unexplored direction of the current item, records where the focus went, and when all four
// directions of an item are known it follows known edges to the nearest item that still has an unexplored direction. Only
// the four D-pad directions are pressed (A and B are probed by tools/dpad0/run_map.py, one run per probe, because they leave
// the screen). The item list comes from ui::frame_items() (widgets.h), so items that were never reached show up as orphans.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "imgui.h"
#include "ui/paint.h"
#include "ui/widgets.h"

namespace blt2::tools {

struct WalkObservation {
  unsigned nav_id = 0;               // ImGui's nav focus (0 = none)
  bool cursor_visible = false;       // the focus ring is meant to be drawn
  std::string state;                 // AppState name after the press
  std::vector<std::string> actions;  // actions the press emitted
  std::vector<ui::ItemRec> items;    // the last frame's registry
  std::vector<ui::TextRec> texts;    // the texts drawn in the last frame (labels of the items)
  const uint8_t* rgba = nullptr;     // the framebuffer (RGBA, w*h*4) or null (GL build)
  int w = 0, h = 0;
};

class FocusWalker {
 public:
  struct Edge {
    bool known = false;
    unsigned to = 0;
    std::vector<std::string> actions;
    std::string state_after;
  };
  struct Node {
    unsigned id = 0;
    std::string name;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool in_registry = false;
    bool enabled = true;
    bool cursor_visible = false;
    int ring_focused = -1;   // focus-yellow pixels in the ring band while this item had the focus
    int ring_idle = -1;      // the same while it did not
    Edge e[4];               // up down left right (ImGuiDir order is left right up down; we use our own: 0 up 1 down 2 left 3 right)
    int visits = 0;
  };

  static const char* dir_name(int d) { return d == 0 ? "up" : d == 1 ? "down" : d == 2 ? "left" : "right"; }

  // after a press (or at the start, press = -1): returns the next direction to press, or -1 when the walk is over
  int look(const WalkObservation& ob, int max_presses = 900) {
    items_ = ob.items;
    for (const ui::ItemRec& it : items_) {
      known_item(it);
      if (labels_.count(it.id) == 0 || labels_[it.id].empty()) labels_[it.id] = label_of(it, ob.texts);
    }
    const unsigned cur = ob.nav_id;
    Node& n = node_for(cur, ob);
    n.visits++;
    last_first_ = n.visits == 1;
    n.cursor_visible = ob.cursor_visible;
    if (ob.rgba != nullptr) measure_rings(ob, cur);
    if (!started_) {
      started_ = true;
      initial_ = cur;
      initial_cursor_ = ob.cursor_visible;
      initial_state_ = ob.state;
    } else if (last_dir_ >= 0) {
      Edge& e = nodes_[prev_].e[last_dir_];
      e.known = true, e.to = cur, e.actions = ob.actions, e.state_after = ob.state;
      if (ob.state != initial_state_) {
        aborted_ = "the board changed to " + ob.state + " after " + dir_name(last_dir_) + " on " + nodes_[prev_].name;
        return -1;
      }
    }
    const unsigned came_from = prev_;
    if (last_dir_ >= 0 && came_from != cur && n.visits == 1) path_.push_back(Way{cur, came_from, last_dir_});   // [DPAD-1] a new item: remember the way in
    prev_ = cur;
    if (presses_ >= max_presses) {
      aborted_ = "press budget used";
      return -1;
    }
    int d = unexplored(cur);
    // [DPAD-1] nothing left to press here and no known edge leads to an item that has something: back out the way we came in (the opposite
    // key of the first arrival; a scrolled list moves its items under the walk, so the recorded edges alone may not lead back)
    if (d < 0) d = step_towards_unexplored(cur);
    while (d < 0 && !path_.empty()) {
      const Way w = path_.back();
      path_.pop_back();
      if (w.child != cur) continue;   // an item we left for good: its way in is of no use from here
      static const int opp[4] = {1, 0, 3, 2};
      d = opp[w.dir];
    }
    last_dir_ = d;
    if (d >= 0) ++presses_;
    return d;
  }

  std::string json(const std::string& state, int w, int h, const std::string& platform) const {
    std::string o;
    char b[256];
    o += "{\n";
    o += "  \"state\": \"" + esc(state) + "\", \"size\": [" + std::to_string(w) + ", " + std::to_string(h) + "], \"platform\": \"" + esc(platform) + "\",\n";
    std::snprintf(b, sizeof b, "  \"initial\": %u, \"initial_cursor_visible\": %s, \"presses\": %d, \"aborted\": \"%s\",\n", initial_,
                  initial_cursor_ ? "true" : "false", presses_, esc(aborted_).c_str());
    o += b;
    o += "  \"items\": [\n";
    bool first = true;
    for (const auto& kv : order_items()) {
      const ui::ItemRec& it = *kv;
      std::snprintf(b, sizeof b, "    %s{\"id\": %u, \"name\": \"", first ? "" : ",", it.id);
      o += b;
      o += esc(it.name);
      o += "\", \"label\": \"" + esc(label_for(it.id));
      std::snprintf(b, sizeof b, "\", \"rect\": [%.0f, %.0f, %.0f, %.0f], \"enabled\": %s, \"scrolled\": %s, \"reached\": %s", it.x0, it.y0, it.x1, it.y1,
                    it.enabled ? "true" : "false", it.scrolled ? "true" : "false", nodes_.count(it.id) != 0 && nodes_.at(it.id).visits > 0 ? "true" : "false");
      o += b;
      const auto nit = nodes_.find(it.id);
      if (nit != nodes_.end()) {
        std::snprintf(b, sizeof b, ", \"ring_focused\": %d, \"ring_idle\": %d", nit->second.ring_focused, nit->second.ring_idle);
        o += b;
      }
      o += "}\n";
      first = false;
    }
    o += "  ],\n  \"nodes\": [\n";
    first = true;
    for (const auto& kv : nodes_) {
      const Node& n = kv.second;
      o += first ? "    " : "    ,";
      first = false;
      std::snprintf(b, sizeof b, "{\"id\": %u, \"name\": \"", n.id);
      o += b;
      o += esc(n.name);
      o += "\", \"label\": \"" + esc(label_for(n.id));
      std::snprintf(b, sizeof b, "\", \"in_registry\": %s, \"cursor_visible\": %s, \"visits\": %d, \"ring_focused\": %d, \"ring_idle\": %d, \"edges\": {",
                    n.in_registry ? "true" : "false", n.cursor_visible ? "true" : "false", n.visits, n.ring_focused, n.ring_idle);
      o += b;
      for (int d = 0; d < 4; ++d) {
        const Edge& e = n.e[d];
        if (d > 0) o += ", ";
        o += "\"" + std::string(dir_name(d)) + "\": ";
        if (!e.known) {
          o += "null";
          continue;
        }
        std::snprintf(b, sizeof b, "{\"to\": %u, \"actions\": [", e.to);
        o += b;
        for (size_t i = 0; i < e.actions.size(); ++i) o += (i ? ", \"" : "\"") + esc(e.actions[i]) + "\"";
        o += "]}";
      }
      o += "}}\n";
    }
    o += "  ]\n}\n";
    return o;
  }

  // numbered rectangles and arrows over the finished frame (the foreground draw list: above every board and card)
  void draw_overlay(ImDrawList* dl, bool arrows = true) const {
    const std::vector<const ui::ItemRec*> ord = order_items();
    std::map<unsigned, int> num;
    for (size_t i = 0; i < ord.size(); ++i) num[ord[i]->id] = int(i) + 1;
    auto center = [&](unsigned id, ImVec2* c) {
      for (const ui::ItemRec* it : ord)
        if (it->id == id) {
          *c = ImVec2((it->x0 + it->x1) * 0.5f, (it->y0 + it->y1) * 0.5f);
          return true;
        }
      return false;
    };
    static const ImU32 kDir[4] = {IM_COL32(80, 170, 255, 255), IM_COL32(255, 150, 40, 255), IM_COL32(200, 90, 255, 255), IM_COL32(40, 220, 200, 255)};
    static const ImVec2 kOff[4] = {ImVec2(-5, 0), ImVec2(5, 0), ImVec2(0, -5), ImVec2(0, 5)};
    for (const ui::ItemRec* it : ord) {
      const auto nit = nodes_.find(it->id);
      const bool reached = nit != nodes_.end() && nit->second.visits > 0;
      const ImU32 c = !it->enabled ? IM_COL32(150, 150, 150, 230) : reached ? IM_COL32(60, 220, 90, 255) : IM_COL32(255, 60, 60, 255);
      dl->AddRect(ImVec2(it->x0, it->y0), ImVec2(it->x1, it->y1), c, 4.0f, 2.0f);
    }
    for (const auto& kv : nodes_) {
      if (!arrows) break;
      ImVec2 a;
      if (!center(kv.first, &a)) continue;
      for (int d = 0; d < 4; ++d) {
        const Edge& e = kv.second.e[d];
        ImVec2 b;
        if (!e.known || e.to == kv.first || !center(e.to, &b)) continue;
        const ImVec2 p0(a.x + kOff[d].x, a.y + kOff[d].y);
        const ImVec2 p1(b.x + kOff[d].x, b.y + kOff[d].y);
        const ImVec2 mid(p0.x + (p1.x - p0.x) * 0.80f, p0.y + (p1.y - p0.y) * 0.80f);
        dl->AddLine(p0, mid, kDir[d], 2.0f);
        const float dx = p1.x - p0.x, dy = p1.y - p0.y, len = std::sqrt(dx * dx + dy * dy);
        if (len > 1.0f) {
          const float ux = dx / len, uy = dy / len;
          dl->AddTriangleFilled(ImVec2(mid.x + ux * 9, mid.y + uy * 9), ImVec2(mid.x - uy * 5, mid.y + ux * 5), ImVec2(mid.x + uy * 5, mid.y - ux * 5), kDir[d]);
        }
      }
    }
    for (const ui::ItemRec* it : ord) {   // the numbers last, on top
      char t[16];
      std::snprintf(t, sizeof t, "%d", num[it->id]);
      const ImVec2 p(it->x0 + 2, it->y0 + 2);
      dl->AddRectFilled(p, ImVec2(p.x + 8.0f * float(std::strlen(t)) + 8, p.y + 18), IM_COL32(0, 0, 0, 220), 3.0f);
      dl->AddText(ImGui::GetFont(), 15.0f, ImVec2(p.x + 4, p.y + 1), it->id == initial_ ? IM_COL32(255, 220, 60, 255) : IM_COL32(255, 255, 255, 255), t);
    }
  }

  const std::string& aborted() const { return aborted_; }
  bool last_first_visit() const { return last_first_; }   // [DPAD-1] the item of the last look() was seen for the first time
  int presses() const { return presses_; }

 private:
  static std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
      if (c == '"' || c == '\\') o += '\\', o += c;
      else if (static_cast<unsigned char>(c) < 0x20) o += ' ';
      else o += c;
    }
    return o;
  }

  // the registry's items, unique by id, in reading order (rows of ~12 px, then x): the numbers of the table
  std::vector<const ui::ItemRec*> order_items() const {
    std::vector<const ui::ItemRec*> v;
    std::set<unsigned> seen;
    for (const auto& kv : all_items_)
      if (seen.insert(kv.first).second) v.push_back(&kv.second);
    std::stable_sort(v.begin(), v.end(), [](const ui::ItemRec* a, const ui::ItemRec* b) {
      const float ra = std::floor(a->y0 / 12.0f), rb = std::floor(b->y0 / 12.0f);
      return ra != rb ? ra < rb : a->x0 < b->x0;
    });
    return v;
  }

  void known_item(const ui::ItemRec& it) { all_items_[it.id] = it; }

  std::string label_for(unsigned id) const {
    const auto it = labels_.find(id);
    return it == labels_.end() ? std::string() : it->second;
  }

  // the item's label: up to three distinct texts drawn inside its rectangle, top to bottom ("1–8 kişi · Parti Modu · ...")
  static std::string label_of(const ui::ItemRec& it, const std::vector<ui::TextRec>& texts) {
    std::vector<const ui::TextRec*> in;
    for (const ui::TextRec& t : texts)
      if (t.cx >= it.x0 - 2 && t.cx <= it.x1 + 2 && t.cy >= it.y0 - 2 && t.cy <= it.y1 + 2) in.push_back(&t);
    std::stable_sort(in.begin(), in.end(), [](const ui::TextRec* a, const ui::TextRec* b) {
      const float ra = std::floor(a->cy / 6.0f), rb = std::floor(b->cy / 6.0f);
      return ra != rb ? ra < rb : a->cx < b->cx;
    });
    std::string out;
    std::set<std::string> seen;
    int n = 0;
    for (const ui::TextRec* t : in) {
      if (!seen.insert(t->s).second || n >= 3) continue;
      std::string s = t->s;
      if (s.size() > 40) {   // cut on a UTF-8 boundary
        size_t k = 38;
        while (k > 0 && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80) --k;
        s = s.substr(0, k) + "...";
      }
      out += (n ? " | " : "") + s;
      ++n;
    }
    return out;
  }

  Node& node_for(unsigned id, const WalkObservation& ob) {
    auto it = nodes_.find(id);
    if (it != nodes_.end()) return it->second;
    Node n;
    n.id = id;
    n.name = id == 0 ? "(none)" : "(not ours)";
    for (const ui::ItemRec& r : ob.items)
      if (r.id == id) {
        n.name = r.name, n.x0 = r.x0, n.y0 = r.y0, n.x1 = r.x1, n.y1 = r.y1, n.in_registry = true, n.enabled = r.enabled;
      }
    return nodes_.emplace(id, n).first->second;
  }

  int unexplored(unsigned id) const {
    const Node& n = nodes_.at(id);
    // [DPAD-1] down and right first (a scrolled list is walked top to bottom), then up and left
    static const int order[4] = {1, 3, 0, 2};
    for (int k = 0; k < 4; ++k)
      if (!n.e[order[k]].known) return order[k];
    return -1;
  }

  // breadth-first over the known edges: the first direction of the shortest path to a node with an unexplored direction
  int step_towards_unexplored(unsigned from) const {
    std::map<unsigned, int> first_dir;
    std::vector<unsigned> queue{from};
    first_dir[from] = -1;
    for (size_t qi = 0; qi < queue.size(); ++qi) {
      const unsigned at = queue[qi];
      const Node& n = nodes_.at(at);
      for (int d = 0; d < 4; ++d) {
        const Edge& e = n.e[d];
        if (!e.known || first_dir.count(e.to) != 0 || nodes_.count(e.to) == 0) continue;
        first_dir[e.to] = at == from ? d : first_dir[at];
        if (unexplored(e.to) >= 0) return first_dir[e.to];
        queue.push_back(e.to);
      }
    }
    return -1;
  }

  // yellow pixels (the focus ring: kFocus 255,210,63) in the band from 5 px inside to 9 px outside the item (the Tab menu strokes
  // its ring on the row's own edge, the boards 4..7 px outside it)
  static int ring_pixels(const WalkObservation& ob, const ui::ItemRec& it) {
    const int x0 = int(it.x0) - 9, y0 = int(it.y0) - 9, x1 = int(it.x1) + 9, y1 = int(it.y1) + 9;
    int n = 0;
    for (int y = std::max(0, y0); y < std::min(ob.h, y1); ++y) {
      for (int x = std::max(0, x0); x < std::min(ob.w, x1); ++x) {
        const bool inner = x >= int(it.x0) + 5 && x < int(it.x1) - 5 && y >= int(it.y0) + 5 && y < int(it.y1) - 5;
        if (inner) continue;
        const uint8_t* p = ob.rgba + (size_t(y) * size_t(ob.w) + size_t(x)) * 4;
        if (std::abs(int(p[0]) - 255) + std::abs(int(p[1]) - 210) + std::abs(int(p[2]) - 63) < 60) ++n;
      }
    }
    return n;
  }

  void measure_rings(const WalkObservation& ob, unsigned focused) {
    for (const ui::ItemRec& it : ob.items) {
      if (!it.enabled) continue;
      auto nit = nodes_.find(it.id);
      if (nit == nodes_.end()) {
        if (it.id != focused) continue;
        Node n;
        n.id = it.id, n.name = it.name, n.x0 = it.x0, n.y0 = it.y0, n.x1 = it.x1, n.y1 = it.y1, n.in_registry = true, n.enabled = true;
        nit = nodes_.emplace(it.id, n).first;
      }
      Node& n = nit->second;
      const int px = ring_pixels(ob, it);
      if (it.id == focused) n.ring_focused = std::max(n.ring_focused, px);
      else n.ring_idle = n.ring_idle < 0 ? px : std::min(n.ring_idle, px);
    }
  }

  std::map<unsigned, Node> nodes_;
  std::map<unsigned, ui::ItemRec> all_items_;
  std::map<unsigned, std::string> labels_;
  std::vector<ui::ItemRec> items_;
  bool started_ = false;
  unsigned initial_ = 0, prev_ = 0;
  bool initial_cursor_ = false;
  std::string initial_state_, aborted_;
  int last_dir_ = -1, presses_ = 0;
  bool last_first_ = false;
  struct Way {
    unsigned child, parent;
    int dir;
  };
  std::vector<Way> path_;   // the way in of every item first visited (DFS backtracking)
};

}  // namespace blt2::tools
