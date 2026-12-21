#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/RingObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/EnhancedGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <deque>
#include <map>
#include <set>
#include <tuple>

using namespace geode::prelude;

static std::string triggerName(int id) {
    switch (id) {
        case 901: return "Move";
        case 1346: return "Rotate";
        case 2067: return "Scale";
        case 1007: return "Alpha";
        case 1006: return "Pulse";
        case 1049: return "Toggle";
        case 1268: return "Spawn";
        case 1347: return "Follow";
        case 1585: return "Animate";
        case 1616: return "Stop";
        default: return fmt::format("Trigger {}", id);
    }
}

// things that can target a group but aren't real triggers
static bool isNotTrigger(int id) {
    switch (id) {
        // jump pads
        case 35: case 67: case 140: case 1332:
        // jump orbs
        case 36: case 84: case 141: case 1022: case 1330: case 1333:
        case 1594: case 1704: case 1751:
        // portals
        case 10: case 11: case 12: case 13: case 45: case 46: case 47:
        case 99: case 101: case 111: case 286: case 287: case 660:
        case 745: case 747: case 749: case 1331: case 1933:
        // coins and collision blocks
        case 142: case 1329: case 1816:
            return true;
        default:
            return false;
    }
}

// calls fn(groupID) for each group the object is really in
template <class F>
static void forEachGroup(GameObject* obj, F&& fn) {
    if (!obj || !obj->m_groups) return;
    int n = std::min<int>(obj->m_groupCount, 10);
    for (int i = 0; i < n; i++) {
        int g = (*obj->m_groups)[i];
        if (g > 0) fn(g);
    }
}

static bool inGroup(GameObject* obj, int id) {
    bool found = false;
    forEachGroup(obj, [&](int g) { found = found || g == id; });
    return found;
}

// group a trigger targets (a Pulse on a color channel is not a group)
static int targetOf(EffectGameObject* e) {
    if (e->m_objectID == 1006 && e->m_pulseTargetType != 1) return 0;
    return e->m_targetGroupID;
}

// second group some triggers use (move-to target, follow, rotate center)
static int secondOf(EffectGameObject* e) {
    return e->m_centerGroupID;
}

struct GroupInfo {
    int objs = 0;
    std::map<int, int> triggers; // trigger object id -> how many
};

static bool isRealTrigger(GameObject* obj) {
    if (!obj || !obj->m_isTrigger) return false;
    if (isNotTrigger(obj->m_objectID)) return false;
    return typeinfo_cast<EffectGameObject*>(obj) != nullptr;
}

static bool targetsGroup(GameObject* obj, int id) {
    if (id <= 0 || !isRealTrigger(obj)) return false;
    auto eff = static_cast<EffectGameObject*>(obj);
    return targetOf(eff) == id || secondOf(eff) == id;
}

// same group id = same colour, like a colour channel swatch
static ccColor3B groupColor(int id) {
    float h = std::fmod(id * 47.f, 360.f) / 60.f;
    float x = 1.f - std::fabs(std::fmod(h, 2.f) - 1.f);
    float r = 0.f, g = 0.f, b = 0.f;
    switch (static_cast<int>(h)) {
        case 0: r = 1.f; g = x; break;
        case 1: r = x; g = 1.f; break;
        case 2: g = 1.f; b = x; break;
        case 3: g = x; b = 1.f; break;
        case 4: r = x; b = 1.f; break;
        default: r = 1.f; b = x; break;
    }
    return ccc3(
        static_cast<GLubyte>(70 + r * 160),
        static_cast<GLubyte>(70 + g * 160),
        static_cast<GLubyte>(70 + b * 160)
    );
}

// the editor only exists sometimes, so always look it up fresh
static EditorUI* currentEditorUI() {
    auto lel = LevelEditorLayer::get();
    return lel ? lel->m_editorUI : nullptr;
}

// trajectory settings, shared by the menu and the PlayLayer hook
static bool g_trajOn = false;
static int g_trajLen = 90;
static PlayerObject* g_fakePlayer = nullptr;
static bool g_fakeDead = false;
static bool g_fakeStop = false;  // prediction ends at things we must not activate
static bool g_simulating = false;
static bool g_fakeHold = false;          // is this path holding jump?
static std::set<GameObject*> g_used;     // pads/orbs already used by this path
static char const* g_stopWhy = "";       // shown in the on-screen readout
static float g_realDt = 0.25f; // step the game last used for the real player

// hitbox tab settings
static bool hbGet(char const* key) { return Mod::get()->getSavedValue<bool>(key, false); }
static int hbTrailLen() { return std::clamp(Mod::get()->getSavedValue<int>("hb-len", 120), 30, 480); }
// the first four keep their old order, the two new ones are added at the end
static char const* HB_KEYS[] = {"hb-player", "hb-inner", "hb-trail", "hb-objects", "hb-inf", "hb-opt"};
static char const* HB_NAMES[] = {"Player Box", "Inner Box", "Trail", "Blocks/Spikes", "Infinite Trail", "Optimize"};
static constexpr int HB_COUNT = 6;

// how many extra boxes may overlap each other when Optimize is on (0 = none)
static int hbOverlap() { return std::clamp(Mod::get()->getSavedValue<int>("hb-overlap", 0), 0, 20); }

// "Infinite Trail" on = the trail is never trimmed, the length setting is ignored
static std::string hbLenText() {
    return std::string(hbGet("hb-inf") ? "Trail: infinite" : "Trail frames");
}

// one saved trail box and which player it belongs to (0 = player 1, 1 = player 2)
struct TrailBox { CCRect r; int who; };

// "Optimize": a box is only kept when it has moved far enough from the last
// kept one. With overlap 0 that is a full box (nothing overlaps); with overlap
// N it is 1/(N+1) of a box, so up to N+1 boxes can cover the same spot
static bool movedEnough(CCRect const& a, CCRect const& b) {
    float dx = std::abs(a.getMidX() - b.getMidX());
    float dy = std::abs(a.getMidY() - b.getMidY());
    float k = static_cast<float>(hbOverlap() + 1);
    return dx >= a.size.width / k || dy >= a.size.height / k;
}

// path search settings; the request is picked up by the next PlayLayer frame
static bool g_pfRequest = false;
// autoplay: the plan from the last search, one action per "step" ticks
static std::vector<char> g_plan;
static int g_planTick = 0, g_planStep = 4;
static bool g_planHeld = false;
// the route is kept and replayed on restarts, only for the same level and start
static bool g_playing = false, g_planStartHeld = false;
static float g_planStartX = 0.f;
static GJGameLevel* g_planLevel = nullptr;
// live bot: learns on the real game, so moving objects and triggers are real
static bool g_live = false;
static int g_liveEvent = 0; // 1 = restart, 2 = died
// A route is a list of presses placed by X position. Depth first: keep a press
// that gets further, undo the previous one when every timing for the next fails.
struct LivePress { float x, end, prevBest; int tryIndex; };
static std::vector<LivePress> g_kept;
static LivePress g_cand = {0.f, 0.f, 0.f, -1}; // tryIndex -1 = no candidate
static float g_liveBest = -1.f, g_liveDeathX = 0.f, g_liveSpeed = 0.9f;
static float g_liveJitter = 0.f, g_livePercent = 0.f;
static int g_liveTry = 0, g_liveAttempts = 0, g_presses = 0;

static void resetLiveSearch() {
    g_kept.clear();
    g_cand = {0.f, 0.f, 0.f, -1};
    g_liveBest = -1.f;
    g_liveJitter = g_livePercent = 0.f;
    g_liveTry = g_liveAttempts = 0;
}

// called once per death
static void nextLivePlan() {
    // how far before the death to press, in level units at 1x speed
    static float const LEAD[] = {75, 60, 90, 45, 105, 120, 30, 135, 150, 165, 190, 220, 260, 300, 360, 15};
    static float const HOLD[] = {4, 50, 140, 400}; // tap, short, long, very long
    g_liveAttempts++;
    if (g_liveBest < 0.f) {
        g_liveBest = g_liveDeathX;
    } else if (g_cand.tryIndex >= 0 && g_liveDeathX > g_liveBest + 30.f) {
        // one block further than before: keep this press
        g_kept.push_back(g_cand);
        g_liveBest = g_liveDeathX;
        g_liveTry = 0;
    }
    float scale = g_liveSpeed / 0.9f;
    for (int guard = 0; guard < 1000; guard++) {
        if (g_liveTry >= 64) {
            if (g_kept.empty()) {
                g_liveTry = 0;
                g_liveJitter = std::fmod(g_liveJitter + 7.f, 15.f);
            } else {
                // dead end: take the last press back and try its next timing
                auto last = g_kept.back();
                g_kept.pop_back();
                g_liveBest = last.prevBest;
                g_liveTry = last.tryIndex + 1;
            }
            continue;
        }
        int i = g_liveTry++;
        float x = g_liveBest - (LEAD[i % 16] + g_liveJitter) * scale;
        float after = g_kept.empty() ? 0.f : g_kept.back().end;
        if (x <= after) continue; // would overlap the previous press
        g_cand = {x, x + HOLD[i / 16] * scale, g_liveBest, i};
        return;
    }
    g_cand.tryIndex = -1;
}

static bool liveHeld(float x) {
    for (auto const& p : g_kept) {
        if (x >= p.x && x < p.end) return true;
    }
    return g_cand.tryIndex >= 0 && x >= g_cand.x && x < g_cand.end;
}
static char const* pfLiveText() { return g_live ? "Live Bot: ON" : "Live Bot: OFF"; }
static char const* pfAutoText() {
    return Mod::get()->getSavedValue<bool>("pf-auto", false) ? "Autoplay: ON" : "Autoplay: OFF";
}
static char const* PF_METHODS[] = {"Branch", "Wide", "Random"};
static int pfMethod() { return std::clamp(Mod::get()->getSavedValue<int>("pf-method", 0), 0, 2); }
static int pfStep() { return std::clamp(Mod::get()->getSavedValue<int>("pf-step", 4), 1, 8); }
static std::string pfMethodText() { return fmt::format("Spread: {}", PF_METHODS[pfMethod()]); }
static std::string pfStepText() { return fmt::format("Step: {} ticks", pfStep()); }

static std::string lenText() {
    return fmt::format("Max: {} ({:.1f}s)", g_trajLen, g_trajLen / 240.f);
}

// pathfinder tab: tracking only for now, no searching yet
struct ClickInfo {
    double down;          // level time of the press
    double held = -1.0;   // seconds held, -1 while still held
    float x, y, speed;
};
static std::deque<ClickInfo> g_clicks; // last few player 1 clicks
static int g_swifts = 0;

// swift = pressed and released on the same frame (240 TPS tick), so 0 ticks held
static constexpr int SWIFT_TICKS = 0;

static char const* speedName(float s) {
    return s < 0.8f ? "0.5x" : s < 1.0f ? "1x" : s < 1.2f ? "2x" : s < 1.45f ? "3x" : "4x";
}

$on_mod(Loaded) {
    g_trajOn = Mod::get()->getSavedValue<bool>("traj-on", false);
    g_trajLen = std::clamp(Mod::get()->getSavedValue<int>("traj-len", 600), 30, 1200);
}

// ---------------------------------------------------------------
// The mod menu window: tabs on the left, content on the right.
// Drag it by the title bar. It does NOT block anything behind it.
// m_ui is only set when the menu is opened inside the editor;
// the Groups / Channels tabs need it, Trajectory does not.
// ---------------------------------------------------------------
class ModMenuWindow : public Popup {
public:
    static inline ModMenuWindow* s_instance = nullptr;

protected:
    static constexpr float W = 440.f;
    static constexpr float H = 260.f;
    static constexpr float TAB_W = 96.f;

    struct Tab {
        std::string name;
        std::vector<CCNode*> nodes;
        ButtonSprite* btn;
    };

    struct Scan {
        std::vector<GameObject*> members;
        std::vector<GameObject*> triggers;
        std::map<int, int> triggerTypes;
    };

    EditorUI* m_ui = nullptr;
    TextInput* m_input = nullptr;
    TextInput* m_trajIn = nullptr;
    TextInput* m_hbLenIn = nullptr;
    TextInput* m_hbOvIn = nullptr;
    CCLabelBMFont* m_info = nullptr;
    std::vector<Tab> m_tabs;
    std::vector<CCNode*> m_rows;
    std::vector<std::pair<int, GroupInfo>> m_groupList;
    CCLabelBMFont* m_pageLabel = nullptr;
    int m_listTab = -1;
    int m_page = 0;
    ButtonSprite* m_trajSpr = nullptr;
    CCLabelBMFont* m_trajLenLbl = nullptr;
    bool m_dragging = false;
    CCPoint m_last = {0.f, 0.f};

    bool init(EditorUI* ui) {
        if (!Popup::init(W, H)) return false;
        m_ui = ui;
        s_instance = this;
        this->setTitle("Mod Menu v6");

        // no dark overlay behind the window
        this->setOpacity(0);
        this->scheduleUpdate();

        float panelH = H - 48.f;
        float panelY = -H / 2 + 10.f + panelH / 2;
        float left = -W / 2 + 8.f;
        float contentW = W - 16.f - TAB_W - 6.f;
        this->addPanel({left + TAB_W / 2, panelY}, {TAB_W, panelH});
        this->addPanel({left + TAB_W + 6.f + contentW / 2, panelY}, {contentW, panelH});

        this->buildGroupsTab();
        this->buildListTab();
        this->buildTrajTab();
        this->buildHitboxTab();
        this->buildPathTab();
        this->selectTab(std::clamp(Mod::get()->getSavedValue<int>("last-tab", 0), 0, static_cast<int>(m_tabs.size()) - 1));
        return true;
    }

    void update(float) override {
        this->setOpacity(0);
    }

    ~ModMenuWindow() {
        if (s_instance == this) s_instance = nullptr;
    }

    // ---------- layout helpers ----------
    void addPanel(CCPoint center, CCSize size) {
        auto p = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
        p->setContentSize(size);
        p->setColor({0, 0, 0});
        p->setOpacity(90);
        m_buttonMenu->addChildAtPosition(p, Anchor::Center, center);
        p->setZOrder(-5);
    }

    CCMenuItemSpriteExtra* addBtn(char const* text, CCPoint off, SEL_MenuHandler cb, float scale = 0.65f) {
        auto spr = ButtonSprite::create(text);
        spr->setScale(scale);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
        m_buttonMenu->addChildAtPosition(btn, Anchor::Center, off);
        return btn;
    }

    int addTab(char const* name) {
        int i = static_cast<int>(m_tabs.size());
        auto spr = ButtonSprite::create(name);
        spr->setScale(0.65f);
        spr->setCascadeColorEnabled(true);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(ModMenuWindow::onTab));
        btn->setTag(i);
        m_buttonMenu->addChildAtPosition(
            btn, Anchor::Center, {-W / 2 + 8.f + TAB_W / 2, 70.f - i * 34.f}
        );
        m_tabs.push_back({name, {}, spr});
        return i;
    }

    void selectTab(int index) {
        Mod::get()->setSavedValue<int>("last-tab", index);
        for (int t = 0; t < static_cast<int>(m_tabs.size()); t++) {
            bool on = (t == index);
            for (auto n : m_tabs[t].nodes) n->setVisible(on);
            m_tabs[t].btn->setColor(on ? ccc3(255, 255, 255) : ccc3(120, 120, 120));
        }
        for (auto r : m_rows) r->setVisible(false);
        if (index == m_listTab) this->rebuildList(true);
    }

    void onTab(CCObject* sender) {
        this->selectTab(static_cast<CCNode*>(sender)->getTag());
    }

    // true when the editor is open, otherwise tells the user why not
    bool needEditor() {
        if (m_ui) return true;
        m_info->setString("Open the level editor\nto use group tools.");
        return false;
    }

    // label, "-", typeable value, "+" on one row
    TextInput* numberRow(int tab, float y, CCLabelBMFont* label, int value,
                         SEL_MenuHandler cb, int step, std::function<void(int)> onType) {
        float cx = 51.f;
        auto minus = this->makeBtn("-", cb, 0.6f);
        auto plus = this->makeBtn("+", cb, 0.6f);
        minus->setTag(-step);
        plus->setTag(step);

        auto in = TextInput::create(70.f, "0");
        in->setScale(0.65f);
        in->setCommonFilter(CommonFilter::Uint);
        in->setMaxCharCount(4);
        in->setString(std::to_string(value));
        in->setCallback([onType](std::string const& s) {
            if (!s.empty()) onType(std::atoi(s.c_str()));
        });

        label->setScale(0.6f);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, {cx - 90.f, y});
        m_buttonMenu->addChildAtPosition(minus, Anchor::Center, {cx - 10.f, y});
        m_mainLayer->addChildAtPosition(in, Anchor::Center, {cx + 40.f, y});
        m_buttonMenu->addChildAtPosition(plus, Anchor::Center, {cx + 90.f, y});
        for (CCNode* n : {static_cast<CCNode*>(label), static_cast<CCNode*>(minus),
                          static_cast<CCNode*>(in), static_cast<CCNode*>(plus)})
            m_tabs[tab].nodes.push_back(n);
        return in;
    }

    // ---------- the "Groups" tab ----------
    // x centres for a row of items, gap apart, centred on cx
    static std::vector<float> rowX(std::vector<float> const& w, float gap, float cx) {
        float total = gap * (w.size() - 1);
        for (auto x : w) total += x;
        std::vector<float> out;
        float cur = cx - total / 2;
        for (auto x : w) { out.push_back(cur + x / 2); cur += x + gap; }
        return out;
    }

    CCMenuItemSpriteExtra* makeBtn(char const* text, SEL_MenuHandler cb, float scale) {
        auto spr = ButtonSprite::create(text);
        spr->setScale(scale);
        return CCMenuItemSpriteExtra::create(spr, this, cb);
    }

    void buildGroupsTab() {
        int g = this->addTab("Groups");
        auto reg = [&](CCNode* n) { m_tabs[g].nodes.push_back(n); };
        float cx = 51.f; // centre of the content panel

        // row 1: input + View + Selected
        m_input = TextInput::create(90.f, "Group ID");
        m_input->setCommonFilter(CommonFilter::Uint);
        m_input->setMaxCharCount(5);
        if (int last = Mod::get()->getSavedValue<int>("last-group", 0); last > 0)
            m_input->setString(std::to_string(last));
        auto view = this->makeBtn("View", menu_selector(ModMenuWindow::onView), 0.5f);
        auto used = this->makeBtn("Selected", menu_selector(ModMenuWindow::onUseSelected), 0.5f);
        auto xs = rowX({90.f, view->getScaledContentSize().width, used->getScaledContentSize().width}, 8.f, cx);
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {xs[0], 62.f});
        m_buttonMenu->addChildAtPosition(view, Anchor::Center, {xs[1], 62.f});
        m_buttonMenu->addChildAtPosition(used, Anchor::Center, {xs[2], 62.f});
        reg(m_input); reg(view); reg(used);

        m_info = CCLabelBMFont::create(
            m_ui ? "Type a group ID and tap View.\nLeave it empty for the whole level."
                 : "Open the level editor\nto use group tools.",
            "chatFont.fnt"
        );
        m_info->setScale(0.75f);
        m_mainLayer->addChildAtPosition(m_info, Anchor::Center, {cx, 0.f});
        reg(m_info);

        // bottom row: Select Objects / Select Triggers / Go To
        auto bo = this->makeBtn("Select Objects", menu_selector(ModMenuWindow::onSelectObjects), 0.5f);
        auto bt = this->makeBtn("Select Triggers", menu_selector(ModMenuWindow::onSelectTriggers), 0.5f);
        auto bg = this->makeBtn("Go To", menu_selector(ModMenuWindow::onGoTo), 0.5f);
        auto bx = rowX({
            bo->getScaledContentSize().width,
            bt->getScaledContentSize().width,
            bg->getScaledContentSize().width
        }, 10.f, cx);
        m_buttonMenu->addChildAtPosition(bo, Anchor::Center, {bx[0], -75.f});
        m_buttonMenu->addChildAtPosition(bt, Anchor::Center, {bx[1], -75.f});
        m_buttonMenu->addChildAtPosition(bg, Anchor::Center, {bx[2], -75.f});
        reg(bo); reg(bt); reg(bg);
    }

    int getId() {
        std::string s(m_input->getString());
        int id = s.empty() ? 0 : std::atoi(s.c_str());
        Mod::get()->setSavedValue<int>("last-group", id);
        return id;
    }

    // id > 0: that group only. id <= 0 (empty box): the whole level.
    Scan scan(int id) {
        Scan s;
        if (!m_ui) return s;
        bool all = id <= 0;
        for (auto obj : CCArrayExt<GameObject*>(m_ui->m_editorLayer->m_objects)) {
            if (!obj) continue;
            if (all || inGroup(obj, id)) s.members.push_back(obj);
            if (all ? isRealTrigger(obj) : targetsGroup(obj, id)) {
                s.triggers.push_back(obj);
                s.triggerTypes[obj->m_objectID]++;
            }
        }
        return s;
    }

    void refresh() {
        if (!this->needEditor()) return;
        int id = this->getId();
        auto s = this->scan(id);
        std::string t = (id > 0)
            ? fmt::format("Group {}\nObjects in group: {}\nTriggers targeting it: {}",
                id, s.members.size(), s.triggers.size())
            : fmt::format("Whole level\nObjects: {}\nTriggers: {}",
                s.members.size(), s.triggers.size());
        int k = 0;
        for (auto& [oid, count] : s.triggerTypes) {
            t += (k == 0 ? "\n" : (k % 3 == 0 ? ",\n" : ", "));
            t += fmt::format("{} x{}", triggerName(oid), count);
            k++;
        }
        m_info->setString(t.c_str());
    }

    // ---------- the "Channels" tab: every group in the level ----------
    static constexpr int ROWS = 5;

    void buildListTab() {
        m_listTab = this->addTab("Channels");
        int t = m_listTab;
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;

        auto prev = this->makeBtn("<", menu_selector(ModMenuWindow::onPrevPage), 0.5f);
        auto next = this->makeBtn(">", menu_selector(ModMenuWindow::onNextPage), 0.5f);
        m_pageLabel = CCLabelBMFont::create("", "bigFont.fnt");
        m_pageLabel->setScale(0.4f);
        m_buttonMenu->addChildAtPosition(prev, Anchor::Center, {cx - 95.f, -92.f});
        m_buttonMenu->addChildAtPosition(next, Anchor::Center, {cx + 95.f, -92.f});
        m_mainLayer->addChildAtPosition(m_pageLabel, Anchor::Center, {cx, -92.f});
        reg(prev); reg(next); reg(m_pageLabel);

        auto free = this->makeBtn("Next Free Group", menu_selector(ModMenuWindow::onNextFree), 0.45f);
        m_buttonMenu->addChildAtPosition(free, Anchor::Center, {cx, -73.f});
        reg(free);
    }

    void dropRows() {
        for (auto r : m_rows) r->removeFromParent();
        m_rows.clear();
    }

    void collectGroups() {
        m_groupList.clear();
        if (!m_ui) return;
        std::map<int, GroupInfo> all;
        for (auto obj : CCArrayExt<GameObject*>(m_ui->m_editorLayer->m_objects)) {
            if (!obj) continue;
            forEachGroup(obj, [&](int g) { all[g].objs++; });
            if (isRealTrigger(obj)) {
                auto eff = typeinfo_cast<EffectGameObject*>(obj);
                int g = targetOf(eff);
                int c = secondOf(eff);
                if (g > 0) all[g].triggers[obj->m_objectID]++;
                if (c > 0 && c != g) all[c].triggers[obj->m_objectID]++;
            }
        }
        m_groupList.assign(all.begin(), all.end());
    }

    void rebuildList(bool reload) {
        this->dropRows();
        if (reload) { this->collectGroups(); }
        int total = static_cast<int>(m_groupList.size());
        int pages = std::max(1, (total + ROWS - 1) / ROWS);
        m_page = std::clamp(m_page, 0, pages - 1);
        std::string label = !m_ui
            ? std::string("Open the level editor")
            : (total == 0
                ? std::string("No groups used")
                : fmt::format("Page {}/{}  ({} groups)", m_page + 1, pages, total));
        m_pageLabel->setString(label.c_str());

        float cx = 51.f, rowW = 300.f, rowH = 24.f;
        for (int i = 0; i < ROWS; i++) {
            int idx = m_page * ROWS + i;
            if (idx >= total) break;
            int gid = m_groupList[idx].first;
            auto const& info = m_groupList[idx].second;

            auto node = CCNode::create();
            node->setContentSize({rowW, rowH});
            node->setAnchorPoint({0.5f, 0.5f});

            auto bg = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
            bg->setContentSize({rowW, rowH});
            bg->setColor({0, 0, 0});
            bg->setOpacity(110);
            bg->setPosition({rowW / 2, rowH / 2});
            node->addChild(bg);

            // colour swatch with the group number, like a colour channel
            auto sw = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
            sw->setContentSize({46.f, rowH - 4.f});
            sw->setColor(groupColor(gid));
            sw->setPosition({27.f, rowH / 2});
            node->addChild(sw);

            auto num = CCLabelBMFont::create(std::to_string(gid).c_str(), "bigFont.fnt");
            num->limitLabelWidth(40.f, 0.45f, 0.2f);
            num->setPosition({27.f, rowH / 2});
            node->addChild(num);

            auto cnt = CCLabelBMFont::create(fmt::format("{} obj", info.objs).c_str(), "chatFont.fnt");
            cnt->setAnchorPoint({0.f, 0.5f});
            cnt->limitLabelWidth(40.f, 0.6f, 0.3f);
            cnt->setPosition({56.f, rowH / 2});
            node->addChild(cnt);

            std::string tr;
            int k = 0;
            for (auto const& [oid, count] : info.triggers) {
                if (k++) tr += ", ";
                tr += fmt::format("{} x{}", triggerName(oid), count);
            }
            if (tr.empty()) tr = "no triggers";
            auto trl = CCLabelBMFont::create(tr.c_str(), "chatFont.fnt");
            trl->setAnchorPoint({0.f, 0.5f});
            trl->limitLabelWidth(190.f, 0.6f, 0.3f);
            trl->setPosition({102.f, rowH / 2});
            node->addChild(trl);

            auto btn = CCMenuItemSpriteExtra::create(node, this, menu_selector(ModMenuWindow::onRow));
            btn->setTag(gid);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {cx, 62.f - i * 28.f});
            m_rows.push_back(btn);
        }
    }

    // lowest group ID that no object uses or targets
    void onNextFree(CCObject*) {
        if (!this->needEditor()) return;
        this->collectGroups();
        int id = 1;
        for (auto const& entry : m_groupList) { // sorted by ID
            if (entry.first > id) break;
            if (entry.first == id) id++;
        }
        m_input->setString(std::to_string(id));
        this->selectTab(0);
        m_info->setString(fmt::format("Group {} is free.", id).c_str());
    }

    void onPrevPage(CCObject*) { m_page--; this->rebuildList(false); }
    void onNextPage(CCObject*) { m_page++; this->rebuildList(false); }

    // tap a row: jump to the Groups tab with that group loaded
    void onRow(CCObject* sender) {
        int gid = static_cast<CCNode*>(sender)->getTag();
        m_input->setString(std::to_string(gid));
        this->selectTab(0);
        this->refresh();
    }

    // ---------- the "Trajectory" tab ----------
    void buildTrajTab() {
        int t = this->addTab("Trajectory");
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;

        m_trajSpr = ButtonSprite::create(g_trajOn ? "Trajectory: ON" : "Trajectory: OFF");
        m_trajSpr->setScale(0.6f);
        auto tog = CCMenuItemSpriteExtra::create(m_trajSpr, this, menu_selector(ModMenuWindow::onTrajToggle));
        m_buttonMenu->addChildAtPosition(tog, Anchor::Center, {cx, 66.f});
        reg(tog);


        auto note = CCLabelBMFont::create(
            "Green: keep holding  Red: let go\nLine stops at the screen edge.\nFollows the game's step size.", "chatFont.fnt"
        );
        note->setScale(0.6f);
        m_mainLayer->addChildAtPosition(note, Anchor::Center, {cx, 6.f});
        reg(note);

        m_trajLenLbl = CCLabelBMFont::create(lenText().c_str(), "chatFont.fnt");
        m_trajIn = this->numberRow(t, -38.f, m_trajLenLbl, g_trajLen,
            menu_selector(ModMenuWindow::onTrajLen), 30, [this](int v) {
                g_trajLen = std::clamp(v, 30, 1200);
                Mod::get()->setSavedValue<int>("traj-len", g_trajLen);
                m_trajLenLbl->setString(lenText().c_str());
            });

    }

    // ---------- the "Hitbox" tab ----------
    CCLabelBMFont* m_hbLenLbl = nullptr;
    CCLabelBMFont* m_hbOvLbl = nullptr;

    static std::string hbText(int i) {
        return fmt::format("{}: {}", HB_NAMES[i], hbGet(HB_KEYS[i]) ? "ON" : "OFF");
    }

    void buildHitboxTab() {
        int t = this->addTab("Hitbox");
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;
        // 6 toggles: Player, Inner, Trail, Blocks, Infinite Trail, Optimize
        for (int i = 0; i < HB_COUNT; i++) {
            auto btn = this->makeBtn(hbText(i).c_str(), menu_selector(ModMenuWindow::onHbToggle), 0.5f);
            btn->setTag(i);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {cx, 78.f - i * 24.f});
            reg(btn);
        }
        m_hbLenLbl = CCLabelBMFont::create(hbLenText().c_str(), "chatFont.fnt");
        m_hbLenIn = this->numberRow(t, -68.f, m_hbLenLbl, hbTrailLen(),
            menu_selector(ModMenuWindow::onHbLen), 30, [](int v) {
                Mod::get()->setSavedValue<int>("hb-len", std::clamp(v, 30, 480));
            });

        // how many boxes may overlap (used by Optimize)
        m_hbOvLbl = CCLabelBMFont::create("Overlap (0-20)", "chatFont.fnt");
        m_hbOvIn = this->numberRow(t, -92.f, m_hbOvLbl, hbOverlap(),
            menu_selector(ModMenuWindow::onHbOverlap), 1, [](int v) {
                Mod::get()->setSavedValue<int>("hb-overlap", std::clamp(v, 0, 20));
            });
    }

    void onHbOverlap(CCObject* sender) {
        int d = static_cast<CCNode*>(sender)->getTag();
        Mod::get()->setSavedValue<int>("hb-overlap", std::clamp(hbOverlap() + d, 0, 20));
        m_hbOvIn->setString(std::to_string(hbOverlap()));
    }

    void onHbToggle(CCObject* sender) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        int i = btn->getTag();
        Mod::get()->setSavedValue<bool>(HB_KEYS[i], !hbGet(HB_KEYS[i]));
        static_cast<ButtonSprite*>(btn->getNormalImage())->setString(hbText(i).c_str());
        // Infinite Trail changes what the length label says
        m_hbLenLbl->setString(hbLenText().c_str());
    }

    void onHbLen(CCObject* sender) {
        int d = static_cast<CCNode*>(sender)->getTag();
        Mod::get()->setSavedValue<int>("hb-len", std::clamp(hbTrailLen() + d, 30, 480));
        m_hbLenLbl->setString(hbLenText().c_str());
        m_hbLenIn->setString(std::to_string(hbTrailLen()));
    }

    void onTrajToggle(CCObject*) {
        g_trajOn = !g_trajOn;
        Mod::get()->setSavedValue<bool>("traj-on", g_trajOn);
        m_trajSpr->setString(g_trajOn ? "Trajectory: ON" : "Trajectory: OFF");
    }

    void onTrajLen(CCObject* sender) {
        int d = static_cast<CCNode*>(sender)->getTag();
        g_trajLen = std::clamp(g_trajLen + d, 30, 1200);
        Mod::get()->setSavedValue<int>("traj-len", g_trajLen);
        m_trajLenLbl->setString(lenText().c_str());
        m_trajIn->setString(std::to_string(g_trajLen));
    }

    // ---------- the "Pathfinder" tab ----------
    static char const* pfText() {
        return hbGet("pf-on") ? "Tracker: ON" : "Tracker: OFF";
    }

    void buildPathTab() {
        int t = this->addTab("Pathfinder");
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;

        auto tog = this->makeBtn(pfText(), menu_selector(ModMenuWindow::onPfToggle), 0.6f);
        m_buttonMenu->addChildAtPosition(tog, Anchor::Center, {cx, 66.f});
        reg(tog);

        auto autoBtn = this->makeBtn(pfAutoText(), menu_selector(ModMenuWindow::onPfAuto), 0.6f);
        m_buttonMenu->addChildAtPosition(autoBtn, Anchor::Center, {cx, 30.f});
        reg(autoBtn);

        auto method = this->makeBtn(pfMethodText().c_str(), menu_selector(ModMenuWindow::onPfMethod), 0.6f);
        auto step = this->makeBtn(pfStepText().c_str(), menu_selector(ModMenuWindow::onPfStep), 0.6f);
        auto go = this->makeBtn("Search", menu_selector(ModMenuWindow::onPfSearch), 0.6f);
        m_buttonMenu->addChildAtPosition(method, Anchor::Center, {cx, -4.f});
        m_buttonMenu->addChildAtPosition(step, Anchor::Center, {cx, -38.f});
        m_buttonMenu->addChildAtPosition(go, Anchor::Center, {cx, -74.f});
        reg(method); reg(step); reg(go);
        auto live = this->makeBtn(pfLiveText(), menu_selector(ModMenuWindow::onPfLive), 0.6f);
        m_buttonMenu->addChildAtPosition(live, Anchor::Center, {cx, -104.f});
        reg(live);
    }

    static void relabel(CCObject* sender, std::string const& text) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        static_cast<ButtonSprite*>(btn->getNormalImage())->setString(text.c_str());
    }

    void onPfMethod(CCObject* sender) {
        Mod::get()->setSavedValue<int>("pf-method", (pfMethod() + 1) % 3);
        relabel(sender, pfMethodText());
    }

    void onPfStep(CCObject* sender) {
        Mod::get()->setSavedValue<int>("pf-step", pfStep() >= 8 ? 1 : pfStep() * 2);
        relabel(sender, pfStepText());
    }

    void onPfLive(CCObject* sender) {
        auto pl = PlayLayer::get();
        if (!g_live && (!pl || !pl->m_isPracticeMode)) {
            Notification::create("Start practice mode first", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        g_live = !g_live;
        g_playing = false;
        if (g_live) {
            resetLiveSearch();
            g_planLevel = pl->m_level;
            g_liveEvent = 1;
        }
        relabel(sender, pfLiveText());
    }

    void onPfAuto(CCObject* sender) {
        g_live = false;
        bool on = !Mod::get()->getSavedValue<bool>("pf-auto", false);
        Mod::get()->setSavedValue<bool>("pf-auto", on);
        relabel(sender, pfAutoText());
        g_playing = false;
        g_pfRequest = on && g_plan.empty() && PlayLayer::get();
    }

    void onPfSearch(CCObject*) {
        g_live = false;
        g_pfRequest = PlayLayer::get() != nullptr;
        Notification::create(g_pfRequest ? "Search queued" : "Open a level first",
            NotificationIcon::Info, 1.5f)->show();
    }

    void onPfToggle(CCObject* sender) {
        Mod::get()->setSavedValue<bool>("pf-on", !hbGet("pf-on"));
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        static_cast<ButtonSprite*>(btn->getNormalImage())->setString(pfText());
    }

    void selectList(std::vector<GameObject*> const& list, char const* what) {
        if (list.empty()) {
            m_info->setString("Nothing to select.");
            return;
        }
        auto arr = CCArray::create();
        for (auto o : list) arr->addObject(o);
        m_ui->deselectAll();
        m_ui->selectObjects(arr, true);
        int got = 0;
        if (auto sel = m_ui->getSelectedObjects()) got = sel->count();
        m_info->setString(fmt::format("Found {} {}\nSelected {}", list.size(), what, got).c_str());
    }

    // View = select the group, jump to it and close the menu
    void onView(CCObject*) {
        if (!this->needEditor()) return;
        int id = this->getId();
        if (id > 0) {
            this->viewGroup(id);
            return;
        }
        // empty box: ask before selecting everything
        Ref<ModMenuWindow> self = this;
        geode::createQuickPopup(
            "Select All?", "No group ID entered.\nSelect the <cy>whole level</c>?",
            "Cancel", "Select All",
            [self](auto, bool yes) {
                // skip if the menu was closed in the meantime
                if (yes && s_instance == self.data()) self->viewGroup(0);
            }
        );
    }

    void viewGroup(int id) {
        auto s = this->scan(id);
        auto& list = s.members.empty() ? s.triggers : s.members;
        if (list.empty()) {
            m_info->setString("Nothing in that group.");
            return;
        }
        auto arr = CCArray::create();
        for (auto o : list) arr->addObject(o);
        m_ui->deselectAll();
        m_ui->selectObjects(arr, true);
        this->focusOn(list);
        std::string msg = (id > 0)
            ? fmt::format("Group {}: {} objects, {} triggers", id, s.members.size(), s.triggers.size())
            : fmt::format("Whole level: {} objects, {} triggers", s.members.size(), s.triggers.size());
        Notification::create(msg, NotificationIcon::Success, 1.5f)->show();
        this->closeWindow();
    }

    void onSelectObjects(CCObject*) {
        if (!this->needEditor()) return;
        int id = this->getId();
        this->selectList(this->scan(id).members, "objects");
    }

    void onSelectTriggers(CCObject*) {
        if (!this->needEditor()) return;
        int id = this->getId();
        this->selectList(this->scan(id).triggers, "triggers");
    }

    // fills the box with the lowest group id of whatever is selected
    void onUseSelected(CCObject*) {
        if (!this->needEditor()) return;
        std::vector<GameObject*> picked;
        if (auto sel = m_ui->getSelectedObjects()) {
            for (auto obj : CCArrayExt<GameObject*>(sel)) picked.push_back(obj);
        }
        if (picked.empty() && m_ui->m_selectedObject) picked.push_back(m_ui->m_selectedObject);

        // a selected trigger gives the group it targets (lowest one),
        // anything else gives the lowest group it is in
        int trigId = 0, groupId = 0;
        for (auto obj : picked) {
            if (!obj) continue;
            if (isRealTrigger(obj)) {
                auto eff = typeinfo_cast<EffectGameObject*>(obj);
                int g = targetOf(eff);
                if (g > 0 && (trigId == 0 || g < trigId)) trigId = g;
            }
            forEachGroup(obj, [&](int g) {
                if (groupId == 0 || g < groupId) groupId = g;
            });
        }
        int startId = trigId > 0 ? trigId : groupId;
        if (startId <= 0) {
            m_info->setString("Select an object or trigger\nthat has a group first.");
            return;
        }
        m_input->setString(std::to_string(startId));
        this->refresh();
    }

    // zoom + scroll the editor so everything in the list is on screen
    void focusOn(std::vector<GameObject*> const& list) {
        if (!m_ui) return;
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (auto o : list) {
            auto p = o->getPosition();
            minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
        }
        auto win = CCDirector::get()->getWinSize();
        float w = (maxX - minX) + 120.f;
        float h = (maxY - minY) + 120.f;
        float zoom = std::clamp(std::min(win.width / w, win.height / h), 0.2f, 1.5f);
        auto layer = m_ui->m_editorLayer->m_objectLayer;
        layer->setScale(zoom);
        layer->setPosition({
            win.width / 2 - (minX + maxX) / 2 * zoom,
            win.height / 2 - (minY + maxY) / 2 * zoom
        });
    }

    void onGoTo(CCObject*) {
        if (!this->needEditor()) return;
        auto s = this->scan(this->getId());
        auto& list = s.members.empty() ? s.triggers : s.members;
        if (list.empty()) {
            m_info->setString("Nothing in that group.");
            return;
        }
        this->focusOn(list);
    }

    // ---------- dragging the window ----------
    CCRect windowRect() {
        CCNode* bg = m_bgSprite;
        auto size = bg->getContentSize();
        auto a = bg->convertToWorldSpace({0.f, 0.f});
        auto b = bg->convertToWorldSpace({size.width, size.height});
        return CCRect(a.x, a.y, b.x - a.x, b.y - a.y);
    }

    void clampToScreen() {
        auto win = CCDirector::get()->getWinSize();
        auto r = this->windowRect();
        float minX = r.origin.x, maxX = r.origin.x + r.size.width;
        float minY = r.origin.y, maxY = r.origin.y + r.size.height;
        float dx = 0.f, dy = 0.f;
        if (minX < 0.f) dx = -minX;
        if (maxX > win.width) dx = win.width - maxX;
        if (minY < 0.f) dy = -minY;
        if (maxY > win.height) dy = win.height - maxY;
        auto pos = m_mainLayer->getPosition();
        m_mainLayer->setPosition({pos.x + dx, pos.y + dy});
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        auto p = touch->getLocation();
        auto r = this->windowRect();
        // touches outside the window go through
        if (!r.containsPoint(p)) return false;
        float top = r.origin.y + r.size.height;
        m_dragging = p.y > top - 36.f;
        m_last = p;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_dragging) return;
        auto p = touch->getLocation();
        auto pos = m_mainLayer->getPosition();
        m_mainLayer->setPosition({pos.x + (p.x - m_last.x), pos.y + (p.y - m_last.y)});
        m_last = p;
        this->clampToScreen();
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override { m_dragging = false; }
    void ccTouchCancelled(CCTouch*, CCEvent*) override { m_dragging = false; }

public:
    void closeWindow() { this->onClose(nullptr); }

    static ModMenuWindow* create(EditorUI* ui) {
        auto ret = new ModMenuWindow();
        if (ret->init(ui)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

static void toggleMenu() {
    if (ModMenuWindow::s_instance) {
        ModMenuWindow::s_instance->closeWindow();
        return;
    }
    if (auto w = ModMenuWindow::create(currentEditorUI())) w->show();
}

// ---------------------------------------------------------------
// The floating icon: drag it anywhere, tap it to open/close the menu.
// Its position is remembered.
// ---------------------------------------------------------------
class FloatingIcon : public CCLayer {
protected:
    CCPoint m_start = {0.f, 0.f};
    CCPoint m_last = {0.f, 0.f};
    bool m_down = false;
    bool m_dragged = false;
    std::function<void()> m_onTap;

    bool init(std::function<void()> onTap) {
        if (!CCLayer::init()) return false;
        m_onTap = std::move(onTap);

        auto spr = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
        spr->setContentSize({40.f, 28.f});
        spr->setColor({60, 200, 60});
        auto size = spr->getContentSize();
        this->setContentSize(size);
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({0.5f, 0.5f});
        spr->setPosition({size.width / 2, size.height / 2});
        this->addChild(spr);

        auto lbl = CCLabelBMFont::create("Mod", "bigFont.fnt");
        lbl->setScale(0.45f);
        lbl->setPosition({size.width / 2, size.height / 2});
        this->addChild(lbl);

        auto win = CCDirector::get()->getWinSize();
        float x = Mod::get()->getSavedValue<float>("icon-x", win.width - 30.f);
        float y = Mod::get()->getSavedValue<float>("icon-y", win.height - 120.f);
        this->setPosition({x, y});
        this->clampToScreen();

        this->setTouchEnabled(true);
        return true;
    }

    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -505, true);
    }

    void clampToScreen() {
        auto win = CCDirector::get()->getWinSize();
        auto size = this->getContentSize();
        float hx = size.width / 2 + 4.f;
        float hy = size.height / 2 + 4.f;
        auto pos = this->getPosition();
        this->setPosition({
            std::clamp(pos.x, hx, win.width - hx),
            std::clamp(pos.y, hy, win.height - hy)
        });
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!this->isVisible()) return false;
        auto local = this->convertToNodeSpace(touch->getLocation());
        auto size = this->getContentSize();
        CCRect hit(-6.f, -6.f, size.width + 12.f, size.height + 12.f);
        if (!hit.containsPoint(local)) return false;
        m_down = true;
        m_dragged = false;
        m_start = touch->getLocation();
        m_last = m_start;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_down) return;
        auto p = touch->getLocation();
        if (!m_dragged) {
            float dx = p.x - m_start.x;
            float dy = p.y - m_start.y;
            if (dx * dx + dy * dy < 64.f) return; // small wiggles still count as a tap
            m_dragged = true;
            m_last = p;
        }
        auto pos = this->getPosition();
        this->setPosition({pos.x + (p.x - m_last.x), pos.y + (p.y - m_last.y)});
        m_last = p;
        this->clampToScreen();
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (!m_down) return;
        m_down = false;
        if (m_dragged) {
            auto pos = this->getPosition();
            Mod::get()->setSavedValue<float>("icon-x", pos.x);
            Mod::get()->setSavedValue<float>("icon-y", pos.y);
        } else if (m_onTap) {
            m_onTap();
        }
    }

    void ccTouchCancelled(CCTouch*, CCEvent*) override {
        m_down = false;
    }

public:
    static FloatingIcon* create(std::function<void()> onTap) {
        auto ret = new FloatingIcon();
        if (ret->init(std::move(onTap))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ---------------------------------------------------------------
// One icon for the whole game. We own it (retain) and move it into
// every scene that opens: main menu, levels, editor, pause, etc.
// ---------------------------------------------------------------
static FloatingIcon* s_icon = nullptr;

// defaults to ON if the setting doesn't exist, so the icon always shows
static bool iconWanted() {
    auto mod = Mod::get();
    return mod->hasSetting("show-group-button")
        ? mod->getSettingValue<bool>("show-group-button")
        : true;
}

static void attachIcon(CCScene* scene) {
    if (!s_icon || !scene) return;
    if (s_icon->getParent() == scene) return;
    s_icon->removeFromParentAndCleanup(false);
    scene->addChild(s_icon, 10000);
}

static void ensureIcon(CCScene* scene) {
    if (!s_icon) {
        s_icon = FloatingIcon::create([]() { toggleMenu(); });
        if (!s_icon) return;
        s_icon->retain();
        s_icon->setID("floating-icon"_spr);

        if (Mod::get()->hasSetting("show-group-button")) {
            listenForSettingChanges<bool>("show-group-button", [](bool on) {
                if (s_icon) s_icon->setVisible(on);
            });
        }
    }
    s_icon->setVisible(iconWanted());
    attachIcon(scene);
}

// every scene change carries the icon along
class $modify(IconDirector, CCDirector) {
    void willSwitchToScene(CCScene* scene) {
        CCDirector::willSwitchToScene(scene);
        ensureIcon(scene);
    }
};

// make sure it exists as soon as the main menu shows
class $modify(IconMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        ensureIcon(CCDirector::get()->getRunningScene());
        return true;
    }
};

// ---------------------------------------------------------------
// Trajectory: copy the real player into a hidden "fake" player, run
// the game's own movement + collision code forward on the copy, and
// draw where it ends up. Two paths: holding and not holding.
// ---------------------------------------------------------------
// what each orb / pad did to the real player, so predictions can copy it
struct Boost { double yVel; bool flips; };
static std::map<int, Boost> g_learned;

static int boostKey(PlayerObject* p, GameObject* obj) {
    int mode = p->m_isShip ? 1 : p->m_isBird ? 2 : p->m_isBall ? 3 : p->m_isDart ? 4
        : p->m_isRobot ? 5 : p->m_isSpider ? 6 : p->m_isSwing ? 7 : 0;
    return obj->m_objectID * 100 + mode * 2 + (p->m_vehicleSize < 1.f ? 1 : 0);
}

static void learnBoost(PlayerObject* p, GameObject* obj, double oldY, bool oldFlip) {
    bool flips = p->m_isUpsideDown != oldFlip;
    if (!flips && p->m_yVelocity == oldY) return; // nothing happened
    // stored as if gravity were normal
    g_learned[boostKey(p, obj)] = {p->m_isUpsideDown ? -p->m_yVelocity : p->m_yVelocity, flips};
}

// only changes the hidden player's movement, never touches the object
static bool applyBoost(PlayerObject* p, GameObject* obj) {
    auto it = g_learned.find(boostKey(p, obj));
    if (it == g_learned.end()) return false;
    if (it->second.flips) p->flipGravity(!p->m_isUpsideDown, true);
    p->m_yVelocity = p->m_isUpsideDown ? -it->second.yVel : it->second.yVel;
    p->m_isOnGround = false;
    return true;
}

// record the real step, so TPS mods and time warp are followed
class $modify(TrajectoryPlayer, PlayerObject) {
    static void liveTick(PlayLayer* pl) {
        auto p1 = pl->m_player1;
        g_liveSpeed = p1->m_playerSpeed;
        bool want = liveHeld(p1->getPositionX());
        if (want == g_planHeld) return;
        g_planHeld = want;
        if (want) g_presses++;
        for (auto p : {p1, pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr}) {
            if (!p) continue;
            if (want) p->pushButton(PlayerButton::Jump);
            else p->releaseButton(PlayerButton::Jump);
        }
    }

    // press or release for this tick, following the plan
    static void playTick(PlayLayer* pl) {
        int i = g_planTick / g_planStep;
        if (i >= static_cast<int>(g_plan.size())) { g_playing = false; return; }
        char a = g_plan[i];
        bool want = a == 1;
        // press the player directly, the same way the simulation does
        auto press = [pl](bool down) {
            for (auto p : {pl->m_player1, pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr}) {
                if (!p) continue;
                if (down) p->pushButton(PlayerButton::Jump);
                else p->releaseButton(PlayerButton::Jump);
            }
            if (down) g_presses++;
        };
        if (want != g_planHeld) {
            press(want);
            g_planHeld = want;
        }
        if (a == 2 && g_planTick % g_planStep == 0) {
            press(true);
            press(false);
        }
        g_planTick++;
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (pl && pl->m_player1 == this && dt > 0.f) {
            g_realDt = dt;
            if (!g_simulating && !m_isDead && g_playing) {
                if (g_live) liveTick(pl);
                else playTick(pl);
            }
        }
        PlayerObject::update(dt);
    }

    // no effects from the simulated player
    void playBumpEffect(int type, GameObject* obj) {
        if (!g_simulating) PlayerObject::playBumpEffect(type, obj);
    }

    void spawnCircle() {
        if (!g_simulating) PlayerObject::spawnCircle();
    }

    void ringJump(RingObject* object, bool skipCheck) {
        auto pl = PlayLayer::get();
        bool real = object && pl && (pl->m_player1 == this || pl->m_player2 == this);
        double oldY = m_yVelocity;
        bool oldFlip = m_isUpsideDown;
        PlayerObject::ringJump(object, skipCheck);
        if (real) learnBoost(this, object, oldY, oldFlip);
    }

    void incrementJumps() {
        if (!g_simulating) PlayerObject::incrementJumps();
    }
};

// apply a mode portal to the simulated player only
static void switchFake(PlayerObject* p, GameObject* portal) {
    if (!portal) return;
    int id = portal->m_objectID;
    if (id != 12 && id != 13 && id != 47 && id != 111 && id != 660 &&
        id != 745 && id != 1331 && id != 1933) return;
    p->toggleFlyMode(id == 13, true);
    p->toggleRollMode(id == 47, true);
    p->toggleBirdMode(id == 111, true);
    p->toggleDartMode(id == 660, true);
    p->toggleRobotMode(id == 745, true);
    p->toggleSpiderMode(id == 1331, true);
    p->toggleSwingMode(id == 1933, true);
}

// keep the simulated player from changing the level
class $modify(TrajectoryGuard, GJBaseGameLayer) {
    void playerTouchedRing(PlayerObject* player, RingObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) {
            if (!g_fakeHold || !object || !player->m_stateRingJump) return; // no unused click: pass through
            int id = object->m_objectID;
            // dash, trigger and teleport orbs can't be predicted safely
            if (id == 1704 || id == 1751 || id == 1594 || id == 3027) {
                g_stopWhy = "special orb"; g_fakeStop = true; return;
            }
            if (!g_used.insert(object).second) return;
            if (applyBoost(player, object)) player->m_stateRingJump = false; // click used up
            else { g_stopWhy = "new orb (hit it once)"; g_fakeStop = true; }
            return;
        }
        GJBaseGameLayer::playerTouchedRing(player, object);
    }
    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) { g_stopWhy = "trigger"; g_fakeStop = true; return; }
        GJBaseGameLayer::playerTouchedTrigger(player, object);
    }
    void bumpPlayer(PlayerObject* player, EffectGameObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) {
            if (!object || !g_used.insert(object).second) return;
            if (!applyBoost(player, object)) { g_stopWhy = "new pad (hit it once)"; g_fakeStop = true; }
            return;
        }
        if (!player || !object) { GJBaseGameLayer::bumpPlayer(player, object); return; }
        double oldY = player->m_yVelocity;
        bool oldFlip = player->m_isUpsideDown;
        GJBaseGameLayer::bumpPlayer(player, object);
        learnBoost(player, object, oldY, oldFlip);
    }
    void playerWillSwitchMode(PlayerObject* player, GameObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) { switchFake(player, object); return; }
        GJBaseGameLayer::playerWillSwitchMode(player, object);
    }
    void switchToFlyMode(PlayerObject* player, GameObject* object, bool noPortal, int type) {
        if (g_fakePlayer && player == g_fakePlayer) { switchFake(player, object); return; }
        GJBaseGameLayer::switchToFlyMode(player, object, noPortal, type);
    }
    void flipGravity(PlayerObject* player, bool flip, bool noEffects) {
        if (g_fakePlayer && player == g_fakePlayer) { player->flipGravity(flip, true); return; }
        GJBaseGameLayer::flipGravity(player, flip, noEffects);
    }
    void toggleDualMode(GameObject* object, bool dual, PlayerObject* player, bool noEffects) {
        if (g_simulating) { g_stopWhy = "dual portal"; g_fakeStop = true; return; }
        GJBaseGameLayer::toggleDualMode(object, dual, player, noEffects);
    }
    void teleportPlayer(TeleportPortalObject* object, PlayerObject* player) {
        if (g_fakePlayer && player == g_fakePlayer) { g_stopWhy = "teleport"; g_fakeStop = true; return; }
        GJBaseGameLayer::teleportPlayer(object, player);
    }
    void pickupItem(EffectGameObject* object) {
        if (g_simulating) { g_stopWhy = "pickup"; g_fakeStop = true; return; }
        GJBaseGameLayer::pickupItem(object);
    }
    void destroyObject(GameObject* object) {
        if (g_simulating) { g_stopWhy = "breakable"; g_fakeStop = true; return; }
        GJBaseGameLayer::destroyObject(object);
    }
};

class $modify(TrajectoryMirror, GJBaseGameLayer) {
    // the hidden player never sees coins, collectibles or dual portals
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int count, float dt) {
        if (!g_fakePlayer || player != g_fakePlayer || !objects) {
            GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
            return;
        }
        std::vector<GameObject*> safe;
        for (int i = 0; i < count; i++) {
            auto obj = (*objects)[i];
            if (!obj) continue;
            auto type = obj->m_objectType;
            if (type == GameObjectType::SecretCoin || type == GameObjectType::UserCoin ||
                type == GameObjectType::Collectible ||
                obj->m_objectID == 286 || obj->m_objectID == 287) continue;
            safe.push_back(obj);
        }
        GJBaseGameLayer::collisionCheckObjects(player, &safe, static_cast<int>(safe.size()), dt);
    }

    // speed portals hit by the hidden player must not change the real game speed
    void updateTimeMod(float speed, bool players, bool noEffects) {
        if (g_simulating) {
            if (g_fakePlayer) g_fakePlayer->m_playerSpeed = speed;
            return;
        }
        GJBaseGameLayer::updateTimeMod(speed, players, noEffects);
    }

    void toggleFlipped(bool flip, bool noEffects) {
        if (!g_simulating) GJBaseGameLayer::toggleFlipped(flip, noEffects);
    }
};

class $modify(TrajectoryObject, EnhancedGameObject) {
    void activatedByPlayer(PlayerObject* player) {
        if (g_fakePlayer && player == g_fakePlayer) return;
        EnhancedGameObject::activatedByPlayer(player);
    }
};

// no portal or pad glow while simulating
class $modify(TrajectoryShine, GameObject) {
    void playShineEffect() {
        if (!g_simulating) GameObject::playShineEffect();
    }
};

class $modify(TrajectoryRing, RingObject) {
    void spawnCircle() {
        if (!g_simulating) RingObject::spawnCircle();
    }
};

static void drawBox(CCDrawNode* d, CCRect const& r, ccColor4F col, float width = 0.4f) {
    CCPoint a = {r.getMinX(), r.getMinY()}, b = {r.getMaxX(), r.getMinY()};
    CCPoint c = {r.getMaxX(), r.getMaxY()}, e = {r.getMinX(), r.getMaxY()};
    d->drawSegment(a, b, width, col);
    d->drawSegment(b, c, width, col);
    d->drawSegment(c, e, width, col);
    d->drawSegment(e, a, width, col);
}

class $modify(TrajectoryPlayLayer, PlayLayer) {
    struct Fields {
        Ref<PlayerObject> fake;
        Ref<PlayerCheckpoint> cp;
        Ref<CCDrawNode> lines[4]; // hold/release for each player
        int turn = 0;
        // path being built, a few steps per frame
        std::vector<CCPoint> pts;
        int job = 0;
        int left = 0;
        float startX = 0.f;
        // cache: finished paths stay on screen until something changes
        std::vector<CCPoint> drawn[4];
        int dirty = 15;       // one bit per line that needs recalculating
        int state[2] = {-1, -1};
        int age = 0;
        std::vector<GameObject*> duals; // dual portals in this level
        bool dualsFound = false;
        Ref<CCDrawNode> boxes;
        std::deque<TrailBox> trail;   // finite trail: one box per frame
        // Infinite Trail: boxes are drawn once into their own node and never
        // redrawn, so the cost per frame stays small however long it gets
        Ref<CCDrawNode> trailNode;
        int trailCount = 0;
        CCRect lastKept[2];
        bool hasLast[2] = {false, false};
        CCLabelBMFont* info = nullptr;
        std::vector<GameObject*> nearby; // hitbox candidates
        int nearbyAge = 0;
        bool linesClear = false;
        Ref<CCDrawNode> found; // best path from the last search
        CCLabelBMFont* foundLbl = nullptr;
        CCLabelBMFont* liveLbl = nullptr;
        ~Fields() {
            if (g_fakePlayer == fake.data()) g_fakePlayer = nullptr;
        }
    };

    // the fake player must never really die
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("PlayLayer::destroyPlayer", Priority::First);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (g_fakePlayer && player == g_fakePlayer) {
            g_fakeDead = true;
            return;
        }
        PlayLayer::destroyPlayer(player, obj);
        // checked afterwards: some calls here don't actually kill
        if (g_live && g_liveEvent == 0 && player && player->m_isDead) {
            g_liveDeathX = player->getPositionX();
            g_liveEvent = 2;
        }
    }

    void resetLevel() {
        g_playing = false;
        g_presses = 0;
        PlayLayer::resetLevel();
        if (m_level != g_planLevel) g_plan.clear();
        bool autoOn = Mod::get()->getSavedValue<bool>("pf-auto", false);
        // replay only if we respawned where the route was searched from
        g_playing = autoOn && !g_plan.empty() && m_player1 &&
            std::abs(m_player1->getPositionX() - g_planStartX) < 1.f;
        g_planTick = 0;
        g_planHeld = g_planStartHeld;
        g_pfRequest = autoOn && g_plan.empty();
        if (g_live && m_isPracticeMode && m_level == g_planLevel) {
            g_playing = true;
            g_planHeld = false;
            g_pfRequest = false;
        } else {
            g_live = false;
        }
        m_fields->trail.clear();
        m_fields->nearby.clear();
        m_fields->nearbyAge = 0;
        if (m_fields->boxes) m_fields->boxes->clear();
        this->clearTrailNode();
        m_fields->left = 0;
        this->clearLines();
    }

    // wipes the Infinite Trail drawing and its bookkeeping
    void clearTrailNode() {
        if (m_fields->trailCount > 0 && m_fields->trailNode) m_fields->trailNode->clear();
        m_fields->trailCount = 0;
        m_fields->hasLast[0] = false;
        m_fields->hasLast[1] = false;
    }

    void clearLines() {
        for (auto& line : m_fields->lines) {
            if (line) line->clear();
        }
        for (auto& path : m_fields->drawn) path.clear();
        if (m_fields->info) m_fields->info->setString("");
        m_fields->dirty = 15;
        m_fields->left = 0;
    }

    bool trajReady() {
        if (!m_player1 || !m_objectLayer) return false;
        for (auto& line : m_fields->lines) {
            if (line) continue;
            auto d = CCDrawNode::create();
            m_objectLayer->addChild(d, 1000);
            line = d;
        }
        if (!m_fields->fake) {
            auto p = PlayerObject::create(1, 1, this, m_objectLayer, true);
            if (!p) return false;
            p->setVisible(false);
            m_objectLayer->addChild(p);
            m_fields->fake = p;
            g_fakePlayer = p;
        }
        if (!m_fields->cp) m_fields->cp = PlayerCheckpoint::create();
        return m_fields->fake && m_fields->cp;
    }

    void trajStart(PlayerObject* src, bool hold) {
        auto fake = m_fields->fake.data();
        auto cp = m_fields->cp.data();
        g_fakeDead = false;
        g_fakeStop = false;
        g_fakeHold = hold;
        g_used.clear();
        g_stopWhy = "";
        if (!m_fields->dualsFound && m_objects) {
            m_fields->dualsFound = true;
            for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
                if (obj && (obj->m_objectID == 286 || obj->m_objectID == 287))
                    m_fields->duals.push_back(obj);
            }
        }
        g_simulating = true;

        src->saveToCheckpoint(cp);
        fake->loadFromCheckpoint(cp);
        // force the same mode and physics as the real player
        fake->m_isShip = src->m_isShip;
        fake->m_isBird = src->m_isBird;
        fake->m_isBall = src->m_isBall;
        fake->m_isDart = src->m_isDart;
        fake->m_isRobot = src->m_isRobot;
        fake->m_isSpider = src->m_isSpider;
        fake->m_isSwing = src->m_isSwing;
        fake->m_isUpsideDown = src->m_isUpsideDown;
        fake->m_isSideways = src->m_isSideways;
        fake->m_isOnGround = src->m_isOnGround;
        fake->m_yVelocity = src->m_yVelocity;
        fake->m_vehicleSize = src->m_vehicleSize;
        fake->m_playerSpeed = src->m_playerSpeed;
        fake->m_gravityMod = src->m_gravityMod;
        fake->m_isDashing = src->m_isDashing;
        fake->m_dashX = src->m_dashX;
        fake->m_dashY = src->m_dashY;
        fake->m_dashAngle = src->m_dashAngle;
        fake->m_dashStartTime = src->m_dashStartTime;
        fake->m_dashRing = src->m_dashRing;
        fake->m_jumpBuffered = src->m_jumpBuffered;
        fake->m_stateRingJump = src->m_stateRingJump;
        fake->m_isOnSlope = src->m_isOnSlope;
        fake->m_wasOnSlope = src->m_wasOnSlope;
        fake->m_yVelocityBeforeSlope = src->m_yVelocityBeforeSlope;
        fake->m_touchingGround = src->m_touchingGround;
        fake->m_accelerationOrSpeed = src->m_accelerationOrSpeed;
        fake->m_isAccelerating = src->m_isAccelerating;
        fake->m_platformerXVelocity = src->m_platformerXVelocity;
        fake->m_isGoingLeft = src->m_isGoingLeft;
        fake->m_gravity = src->m_gravity;
        fake->setPosition(src->getPosition());
        fake->m_isDead = false;
        fake->m_position = src->m_position;
        fake->m_currentSlope = src->m_currentSlope;
        fake->m_lastGroundObject = src->m_lastGroundObject;
        fake->m_preLastGroundObject = src->m_preLastGroundObject;
        fake->m_collidedTopMinY = src->m_collidedTopMinY;
        fake->m_collidedBottomMaxY = src->m_collidedBottomMaxY;
        // forget what the last simulation was touching
        for (auto log : {fake->m_collisionLogTop, fake->m_collisionLogBottom,
                         fake->m_collisionLogLeft, fake->m_collisionLogRight}) {
            if (log) log->removeAllObjects();
        }
        fake->setVisible(false);
        if (fake->m_touchingRings) fake->m_touchingRings->removeAllObjects();
        fake->m_touchedRings.clear();
        // set the input state directly, so click counters see nothing
        fake->m_holdingButtons[static_cast<int>(PlayerButton::Jump)] = hold;
        // if already holding, keep the real buffer state (no free new click)
        bool held = src->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        fake->m_jumpBuffered = hold && (!held || src->m_jumpBuffered);
        fake->m_stateRingJump = hold && (!held || src->m_stateRingJump);

        // Max is counted in 240 TPS ticks, so the look-ahead time stays the same
        m_fields->left = std::min(static_cast<int>(g_trajLen * 0.25f / g_realDt), 4800);
        m_fields->startX = fake->getPositionX();
        m_fields->pts.clear();
        m_fields->pts.push_back(fake->getPosition());
        g_simulating = false;
    }

    // run a small slice of the path; true when the path is finished
    bool trajStep(bool& died) {
        auto fake = m_fields->fake.data();
        float step = g_realDt;
        float scale = std::max(0.2f, m_objectLayer->getScale());
        float reach = CCDirector::get()->getWinSize().width / scale;
        auto inRange = [&] { return std::abs(fake->getPositionX() - m_fields->startX) < reach; };
        g_simulating = true;
        // at most about 1 ms of work per frame, however heavy the level is
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; m_fields->left > 0 && !g_fakeDead && !g_fakeStop && inRange(); i++) {
            if (i % 4 == 0 && i > 0 && std::chrono::steady_clock::now() - start > std::chrono::microseconds(1000)) break;
            fake->update(step);
            fake->updateRotation(step);
            // never let the hidden player touch a dual portal
            auto box = fake->getObjectRect();
            box = CCRect(box.origin.x - 8.f, box.origin.y - 8.f, box.size.width + 16.f, box.size.height + 16.f);
            for (auto portal : m_fields->duals) {
                if (box.intersectsRect(portal->getObjectRect())) {
                    g_stopWhy = "dual portal"; g_fakeStop = true; break;
                }
            }
            if (g_fakeStop) break;
            this->checkCollisions(fake, step, false);
            m_fields->pts.push_back(fake->getPosition());
            m_fields->left--;
        }
        g_simulating = false;
        died = g_fakeDead;
        return m_fields->left <= 0 || g_fakeDead || g_fakeStop || !inRange();
    }

    void trajDraw(CCDrawNode* d, std::vector<CCPoint> const& pts, bool died, ccColor4F col) {
        if (pts.size() < 2) return;
        // draw at most ~220 segments, long lines don't need every point
        size_t stride = std::max<size_t>(1, pts.size() / 220);
        size_t prev = 0;
        for (size_t i = stride; i < pts.size(); i += stride) {
            d->drawSegment(pts[prev], pts[i], 0.8f, col);
            prev = i;
        }
        if (prev + 1 < pts.size()) d->drawSegment(pts[prev], pts.back(), 0.8f, col);
        if (died) {
            // player hitbox where the path dies
            auto r = m_fields->fake->getObjectRect();
            drawBox(d, r, ccc4f(1.f, 0.f, 0.f, 1.f), 0.5f);
        }
    }

    // mark lines as outdated only when the player does something new
    void checkChanges(PlayerObject* p, int i) {
        bool hold = p->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        int flags[] = {p->m_isUpsideDown, p->m_isShip, p->m_isBird, p->m_isBall,
            p->m_isDart, p->m_isRobot, p->m_isSpider, p->m_isSwing, p->m_isDashing,
            p->m_isGoingLeft, p->m_vehicleSize < 1.f};
        int state = static_cast<int>(p->m_playerSpeed * 100.f);
        for (int f : flags) state = state * 2 + (f ? 1 : 0);
        int bits = 3 << (i * 2);
        if (state != m_fields->state[i]) {
            m_fields->state[i] = state;
            m_fields->dirty |= bits;
        }
        // drifted away from the line that matches the current input?
        auto const& path = m_fields->drawn[i * 2 + (hold ? 0 : 1)];
        if (path.empty()) return;
        auto pos = p->getPosition();
        for (auto const& pt : path) {
            float dx = pt.x - pos.x, dy = pt.y - pos.y;
            if (dx * dx + dy * dy < 64.f) return;
        }
        m_fields->dirty |= bits;
    }

    void drawHitboxes() {
        if (!m_player1 || !m_objectLayer) return;
        if (!m_fields->boxes) {
            auto node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1001);
            m_fields->boxes = node;
        }
        auto d = m_fields->boxes.data();
        d->clear();
        bool outer = hbGet("hb-player"), inner = hbGet("hb-inner");
        bool trail = hbGet("hb-trail"), objects = hbGet("hb-objects");
        bool inf = hbGet("hb-inf"), opt = hbGet("hb-opt");

        if (!outer && !inner && !trail && !objects) {
            m_fields->trail.clear();
            this->clearTrailNode();
            return;
        }

        PlayerObject* players[] = {m_player1, m_gameState.m_isDualMode ? m_player2 : nullptr};

        // Infinite Trail lives in its own node, the finite one in the deque
        if (!trail || !inf) this->clearTrailNode();
        if (!trail || inf) m_fields->trail.clear();
        if (trail && inf && !m_fields->trailNode) {
            auto node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1001);
            m_fields->trailNode = node;
        }

        auto const trailColor = ccc4f(1.f, 0.6f, 0.f, 0.5f);
        for (int who = 0; who < 2; who++) {
            auto p = players[who];
            if (!p) continue;
            CCRect box = p->getObjectRect();
            if (trail && !p->m_isDead) {
                if (inf) {
                    // Optimize: skip a box that still overlaps the last kept one
                    auto& last = m_fields->lastKept[who];
                    if (!opt || !m_fields->hasLast[who] || movedEnough(box, last)) {
                        drawBox(m_fields->trailNode.data(), box, trailColor);
                        last = box;
                        m_fields->hasLast[who] = true;
                        m_fields->trailCount++;
                    }
                } else {
                    m_fields->trail.push_back({box, who});
                }
            }
            if (outer) drawBox(d, box, ccc4f(1.f, 0.f, 0.f, 1.f));
            if (inner) drawBox(d, static_cast<GameObject*>(p)->getObjectRect(0.3f, 0.3f), ccc4f(0.2f, 0.6f, 1.f, 1.f));
        }

        if (trail && !inf) {
            size_t cap = static_cast<size_t>(hbTrailLen()) * (players[1] ? 2 : 1);
            while (m_fields->trail.size() > cap) m_fields->trail.pop_front();
            CCRect kept[2];
            bool haveKept[2] = {false, false};
            for (auto const& t : m_fields->trail) {
                if (opt) {
                    // overlapping boxes of the same player are not drawn
                    if (haveKept[t.who] && !movedEnough(t.r, kept[t.who])) continue;
                    kept[t.who] = t.r;
                    haveKept[t.who] = true;
                }
                drawBox(d, t.r, trailColor);
            }
        }

        if (!objects || !m_objects) {
            m_fields->nearby.clear();
            m_fields->nearbyAge = 0;
            return;
        }
        float range = CCDirector::get()->getWinSize().width / std::max(0.2f, m_objectLayer->getScale());
        auto centre = m_player1->getPosition();
        auto isClose = [&](GameObject* obj, float r) {
            return std::abs(obj->getPositionX() - centre.x) <= r &&
                std::abs(obj->getPositionY() - centre.y) <= r;
        };
        // scan the whole level only every 10 frames, with a wider margin
        if (m_fields->nearbyAge-- <= 0) {
            m_fields->nearbyAge = 9;
            m_fields->nearby.clear();
            for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isTrigger || obj->m_objectType == GameObjectType::Decoration) continue;
                if (isClose(obj, range * 1.5f)) m_fields->nearby.push_back(obj);
            }
        }
        // Optimize: only the area around the player, and identical stacked boxes once
        float objRange = opt ? range * 0.6f : range;
        std::set<std::tuple<int, int, int, int, int>> seen;
        // current rects every frame, so moving objects stay accurate
        for (auto obj : m_fields->nearby) {
            if (!isClose(obj, objRange)) continue;
            auto rect = obj->getObjectRect();
            if (opt) {
                auto key = std::make_tuple(
                    static_cast<int>(rect.origin.x), static_cast<int>(rect.origin.y),
                    static_cast<int>(rect.size.width), static_cast<int>(rect.size.height),
                    static_cast<int>(obj->m_objectType)
                );
                if (!seen.insert(key).second) continue;
            }
            auto type = obj->m_objectType;
            bool hazard = type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard;
            bool solid = type == GameObjectType::Solid || type == GameObjectType::Slope;
            drawBox(d, rect, hazard ? ccc4f(1.f, 0.2f, 0.2f, 0.9f)
                : solid ? ccc4f(0.2f, 0.4f, 1.f, 0.9f) : ccc4f(0.2f, 1.f, 0.4f, 0.9f));
        }
    }

    // Tree search over inputs. Every node is replayed from the real player,
    // so no half-restored state is reused. Actions: 0 release, 1 hold,
    // 2 swift (press and release on the same frame).
    void runSearch() {
        if (!this->trajReady() || m_player1->m_isDead) return;
        auto fake = m_fields->fake.data();
        int method = pfMethod(), chunk = pfStep();
        int goal = 14400 / chunk; // up to 60s of route in one search
        bool startHeld = m_player1->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];

        std::deque<std::vector<char>> open = {{}};
        std::set<std::tuple<int, int, int, int>> seen;
        std::vector<char> best;
        std::vector<CCPoint> bestPts;
        bool solved = false;
        int tried = 0;
        auto start = std::chrono::steady_clock::now();

        // hard limit of 10 seconds, the game freezes while this runs
        while (!open.empty() && !solved &&
               std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
            // Branch = depth first, Wide = level by level, Random = any open node
            if (method == 2) std::swap(open[std::rand() % open.size()], open.back());
            auto node = method == 1 ? open.front() : open.back();
            if (method == 1) open.pop_front(); else open.pop_back();

            for (int action = 2; action >= 0 && !solved; action--) {
                auto path = node;
                path.push_back(static_cast<char>(action));
                this->trajStart(m_player1, startHeld);
                g_simulating = true;
                std::vector<CCPoint> pts = {fake->getPosition()};
                bool held = startHeld;
                for (char a : path) {
                    bool want = a == 1;
                    if (want != held) {
                        if (want) fake->pushButton(PlayerButton::Jump);
                        else fake->releaseButton(PlayerButton::Jump);
                        held = want;
                    }
                    g_fakeHold = want || a == 2;
                    if (a == 2) {
                        fake->pushButton(PlayerButton::Jump);
                        fake->releaseButton(PlayerButton::Jump);
                    }
                    for (int i = 0; i < chunk && !g_fakeDead && !g_fakeStop; i++) {
                        fake->update(g_realDt);
                        fake->updateRotation(g_realDt);
                        auto box = fake->getObjectRect();
                        box = CCRect(box.origin.x - 8.f, box.origin.y - 8.f,
                            box.size.width + 16.f, box.size.height + 16.f);
                        for (auto portal : m_fields->duals) {
                            if (box.intersectsRect(portal->getObjectRect())) g_fakeStop = true;
                        }
                        if (g_fakeStop) break;
                        this->checkCollisions(fake, g_realDt, false);
                        pts.push_back(fake->getPosition());
                    }
                    if (g_fakeDead || g_fakeStop) break;
                }
                g_simulating = false;
                tried++;
                if (g_fakeDead || g_fakeStop) continue;
                if (path.size() > best.size()) {
                    best = path;
                    bestPts = pts;
                    solved = static_cast<int>(path.size()) >= goal;
                }
                // drop states that are almost the same as one already queued
                auto key = std::make_tuple(static_cast<int>(path.size()),
                    static_cast<int>(fake->getPositionY()),
                    static_cast<int>(fake->m_yVelocity * 4.0),
                    (fake->m_isUpsideDown ? 2 : 0) + (held ? 1 : 0));
                if (seen.insert(key).second) open.push_back(path);
            }
        }
        m_fields->left = 0;
        m_fields->dirty = 15;

        g_plan = best;
        g_planTick = 0;
        g_planStep = chunk;
        g_planHeld = g_planStartHeld = startHeld;
        g_planStartX = m_player1->getPositionX();
        g_planLevel = m_level;
        g_playing = Mod::get()->getSavedValue<bool>("pf-auto", false);

        if (!m_fields->found) {
            auto node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1002);
            m_fields->found = node;
            m_fields->foundLbl = CCLabelBMFont::create("", "chatFont.fnt");
            m_fields->foundLbl->setScale(0.55f);
            m_fields->foundLbl->setAnchorPoint({0.f, 0.f});
            m_fields->foundLbl->setPosition({5.f, 10.f});
            this->addChild(m_fields->foundLbl, 1000);
        }
        m_fields->found->clear();
        for (size_t i = 1; i < bestPts.size(); i++) {
            m_fields->found->drawSegment(bestPts[i - 1], bestPts[i], 0.8f, ccc4f(0.2f, 1.f, 1.f, 1.f));
        }
        // list the inputs as tick numbers from where the search started
        std::string inputs;
        int shown = 0;
        bool held = startHeld;
        for (size_t i = 0; i < best.size() && shown < 8; i++) {
            bool want = best[i] == 1;
            if (best[i] != 2 && want == held) continue;
            inputs += fmt::format(" {}{}", best[i] == 2 ? "S" : want ? "D" : "U",
                static_cast<int>(i) * chunk);
            held = want;
            shown++;
        }
        auto text = fmt::format("{}: {} {}/{} ticks, {} tried\n{}",
            PF_METHODS[method], solved ? "solved" : "best", best.size() * chunk,
            goal * chunk, tried, inputs);
        m_fields->foundLbl->setString(text.c_str());
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& lbl = m_fields->liveLbl;
        if (g_live && !lbl) {
            lbl = CCLabelBMFont::create("", "chatFont.fnt");
            lbl->setScale(0.6f);
            auto win = CCDirector::get()->getWinSize();
            lbl->setPosition({win.width / 2, win.height - 30.f});
            this->addChild(lbl, 1000);
        }
        if (lbl) {
            lbl->setVisible(g_live);
            lbl->setString(fmt::format("Live Bot: attempt {}, furthest {:.1f}%\njumps kept {}, pressed {}",
                g_liveAttempts + 1, g_livePercent, g_kept.size(), g_presses).c_str());
        }
        if (g_live && g_liveEvent) {
            if (g_liveEvent == 2) {
                g_livePercent = std::max(g_livePercent, this->getCurrentPercent());
                nextLivePlan();
            }
            g_liveEvent = 0;
            // practice checkpoints would skip the start of the route
            this->removeAllCheckpoints();
            this->resetLevel();
            return;
        }
        if (g_pfRequest) {
            g_pfRequest = false;
            this->runSearch();
        }
        this->drawHitboxes();
        if (!g_trajOn || !this->trajReady() || m_player1->m_isDead) {
            if (!m_fields->linesClear) {
                this->clearLines();
                m_fields->linesClear = true;
            }
            return;
        }
        m_fields->linesClear = false;

        bool dual = m_gameState.m_isDualMode && m_player2;
        if (!dual) {
            m_fields->lines[2]->clear();
            m_fields->lines[3]->clear();
            m_fields->drawn[2].clear();
            m_fields->drawn[3].clear();
        }

        this->checkChanges(m_player1, 0);
        if (dual) this->checkChanges(m_player2, 1);

        // slow refresh for moving objects and newly visible parts of the level
        m_fields->age++;
        if (m_fields->age > 20) { // every 20 frames
            m_fields->age = 0;
            m_fields->dirty = 15;
        }

        // start the next outdated path once the last one is done
        if (m_fields->left <= 0) {
            int count = dual ? 4 : 2;
            int job = -1;
            for (int n = 1; n <= count && job < 0; n++) {
                int j = (m_fields->job + n) % count;
                if (m_fields->dirty & (1 << j)) job = j;
            }
            if (job < 0) return; // everything cached: costs almost nothing
            m_fields->job = job;
            m_fields->dirty &= ~(1 << job);
            this->trajStart(job < 2 ? m_player1 : m_player2, job % 2 == 0);
        }
        bool died = false;
        if (!this->trajStep(died)) return; // old line stays on screen meanwhile
        char const* why = died ? "death" : g_fakeStop ? g_stopWhy
            : m_fields->left > 0 ? "screen edge" : "full length";
        m_fields->left = 0;

        int job = m_fields->job;
        bool hold = job % 2 == 0;
        auto const& pts = m_fields->pts;
        auto line = m_fields->lines[job].data();
        line->clear();
        m_fields->drawn[job] = pts;
        if (!m_fields->info) {
            m_fields->info = CCLabelBMFont::create("", "chatFont.fnt");
            m_fields->info->setScale(0.55f);
            m_fields->info->setAnchorPoint({0.f, 0.5f});
            m_fields->info->setPosition({5.f, 75.f});
            this->addChild(m_fields->info, 1000);
        }
        m_fields->info->setString(fmt::format("{}: {} pts, stopped by {}",
            hold ? "Hold" : "Release", pts.size(), why).c_str());
        this->trajDraw(line, pts, died,
            hold ? ccc4f(0.2f, 1.f, 0.2f, 0.9f) : ccc4f(1.f, 0.35f, 0.35f, 0.9f));
    }
};

// ---------------------------------------------------------------
// Pathfinder tracking: record player 1 clicks and show a readout
// ---------------------------------------------------------------
class $modify(PathInput, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto pl = PlayLayer::get();
        if (pl && static_cast<GJBaseGameLayer*>(pl) == this && isPlayer1 && m_player1 &&
            button == static_cast<int>(PlayerButton::Jump)) {
            double now = m_gameState.m_levelTime;
            if (down) {
                g_clicks.push_back({now, -1.0, m_player1->getPositionX(),
                    m_player1->getPositionY(), m_player1->m_playerSpeed});
                if (g_clicks.size() > 4) g_clicks.pop_front();
            } else if (!g_clicks.empty() && g_clicks.back().held < 0.0) {
                auto& c = g_clicks.back();
                c.held = now - c.down;
                if (std::lround(c.held * 240.0) <= SWIFT_TICKS) g_swifts++;
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

class $modify(PathPlayLayer, PlayLayer) {
    struct Fields {
        CCLabelBMFont* hud = nullptr;
    };

    void resetLevel() {
        g_clicks.clear();
        g_swifts = 0;
        PlayLayer::resetLevel();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& hud = m_fields->hud;
        if (!hbGet("pf-on") || !m_player1) {
            if (hud) hud->setVisible(false);
            return;
        }
        if (!hud) {
            hud = CCLabelBMFont::create("", "chatFont.fnt");
            hud->setScale(0.55f);
            hud->setAnchorPoint({0.f, 1.f});
            hud->setPosition({5.f, CCDirector::get()->getWinSize().height - 30.f});
            this->addChild(hud, 1000);
        }
        hud->setVisible(true);

        auto align = [](float y) {
            float a = std::fmod(y, 30.f);
            return a < 0.f ? a + 30.f : a;
        };
        float x = m_player1->getPositionX(), y = m_player1->getPositionY();
        std::string t = fmt::format(
            "X {:.3f}  Y {:.3f}\nSpeed {}  Y vel {:.3f}\nAlign {:.3f}  Swifts {}",
            x, y, speedName(m_player1->m_playerSpeed), m_player1->m_yVelocity,
            align(y), g_swifts);
        for (auto const& c : g_clicks) {
            long ticks = std::lround(c.held * 240.0);
            std::string len = c.held < 0.0 ? std::string("held")
                : fmt::format("{}t{}", ticks, ticks <= SWIFT_TICKS ? " SWIFT" : "");
            t += fmt::format("\n{} @ X {:.2f} Y {:.2f} al {:.2f} {}",
                len, c.x, c.y, align(c.y), speedName(c.speed));
        }
        hud->setString(t.c_str());
    }
};
