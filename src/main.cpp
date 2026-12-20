#include <Geode/Geode.hpp>

#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/CCDirector.hpp>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <map>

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

// the editor only exists sometimes now, so always look it up fresh
static EditorUI* currentEditorUI() {
    auto lel = LevelEditorLayer::get();
    return lel ? lel->m_editorUI : nullptr;
}

// ---------------------------------------------------------------
// The mod menu window: tabs on the left, content on the right.
// Drag it by the title bar. It does NOT block anything behind it.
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

    TextInput* m_input = nullptr;
    CCLabelBMFont* m_info = nullptr;
    std::vector<Tab> m_tabs;
    bool m_dragging = false;
    CCPoint m_last = {0.f, 0.f};

    bool init() {
        if (!Popup::init(W, H)) return false;
        s_instance = this;

        this->setTitle("Mod Menu");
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
        this->selectTab(0);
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
        for (int t = 0; t < static_cast<int>(m_tabs.size()); t++) {
            bool on = (t == index);
            for (auto n : m_tabs[t].nodes) n->setVisible(on);
            m_tabs[t].btn->setColor(on ? ccc3(255, 255, 255) : ccc3(120, 120, 120));
        }
    }

    void onTab(CCObject* sender) {
        this->selectTab(static_cast<CCNode*>(sender)->getTag());
    }

    // ---------- the "Groups" tab ----------
    void buildGroupsTab() {
        int g = this->addTab("Groups");
        auto reg = [&](CCNode* n) { m_tabs[g].nodes.push_back(n); };

        m_input = TextInput::create(100.f, "Group ID");
        m_input->setCommonFilter(CommonFilter::Uint);
        m_input->setMaxCharCount(5);
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {-50.f, 62.f});
        reg(m_input);

        reg(this->addBtn("View", {22.f, 62.f}, menu_selector(ModMenuWindow::onView)));
        reg(this->addBtn("Selected", {95.f, 62.f}, menu_selector(ModMenuWindow::onUseSelected)));

        m_info = CCLabelBMFont::create("Enter a group ID and tap View.", "chatFont.fnt");
        m_info->setScale(0.75f);
        m_mainLayer->addChildAtPosition(m_info, Anchor::Center, {51.f, 0.f});
        reg(m_info);

        reg(this->addBtn("Select Objects", {-25.f, -75.f}, menu_selector(ModMenuWindow::onSelectObjects)));
        reg(this->addBtn("Select Triggers", {72.f, -75.f}, menu_selector(ModMenuWindow::onSelectTriggers)));
        reg(this->addBtn("Go To", {150.f, -75.f}, menu_selector(ModMenuWindow::onGoTo)));
    }

    int getId() {
        std::string s(m_input->getString());
        return s.empty() ? 0 : std::atoi(s.c_str());
    }

    // returns the editor, or tells the user they need to be in one
    EditorUI* needEditor() {
        auto ui = currentEditorUI();
        if (!ui) m_info->setString("Open the level editor\nto use group tools.");
        return ui;
    }

    Scan scan(EditorUI* ui, int id) {
        Scan s;
        for (auto obj : CCArrayExt<GameObject*>(ui->m_editorLayer->m_objects)) {
            if (obj->m_groups) {
                for (int i = 0; i < 10; i++) {
                    if ((*obj->m_groups)[i] == id) { s.members.push_back(obj); break; }
                }
            }
            if (auto eff = typeinfo_cast<EffectGameObject*>(obj)) {
                if (eff->m_targetGroupID == id && !isNotTrigger(obj->m_objectID)) {
                    s.triggers.push_back(obj);
                    s.triggerTypes[obj->m_objectID]++;
                }
            }
        }
        return s;
    }

    void refresh() {
        auto ui = this->needEditor();
        if (!ui) return;

        int id = this->getId();
        if (id <= 0) { m_info->setString("Enter a group ID first."); return; }

        auto s = this->scan(ui, id);
        std::string t = fmt::format(
            "Group {}\nObjects in group: {}\nTriggers targeting it: {}",
            id, s.members.size(), s.triggers.size()
        );
        int k = 0;
        for (auto& [oid, count] : s.triggerTypes) {
            t += (k == 0 ? "\n" : (k % 3 == 0 ? ",\n" : ", "));
            t += fmt::format("{} x{}", triggerName(oid), count);
            k++;
        }
        m_info->setString(t.c_str());
    }

    void selectList(EditorUI* ui, std::vector<GameObject*> const& list, char const* what) {
        if (list.empty()) {
            m_info->setString("Nothing to select.");
            return;
        }
        auto arr = CCArray::create();
        for (auto o : list) arr->addObject(o);
        ui->deselectAll();
        ui->selectObjects(arr, true);
        m_info->setString(fmt::format("Selected {} {}.", list.size(), what).c_str());
    }

    void onView(CCObject*) { this->refresh(); }

    void onSelectObjects(CCObject*) {
        if (auto ui = this->needEditor()) this->selectList(ui, this->scan(ui, this->getId()).members, "objects");
    }

    void onSelectTriggers(CCObject*) {
        if (auto ui = this->needEditor()) this->selectList(ui, this->scan(ui, this->getId()).triggers, "triggers");
    }

    // fills the box with the lowest group id of whatever is selected
    void onUseSelected(CCObject*) {
        auto ui = this->needEditor();
        if (!ui) return;

        int startId = 0;
        if (auto sel = ui->getSelectedObjects()) {
            for (auto obj : CCArrayExt<GameObject*>(sel)) {
                if (!obj->m_groups) continue;
                int n = std::min<int>(obj->m_groupCount, 10);
                for (int i = 0; i < n; i++) {
                    int g = (*obj->m_groups)[i];
                    if (g > 0 && (startId == 0 || g < startId)) startId = g;
                }
            }
        }
        if (startId <= 0) {
            m_info->setString("Select an object that\nhas a group first.");
            return;
        }
        m_input->setString(std::to_string(startId));
        this->refresh();
    }

    void onGoTo(CCObject*) {
        auto ui = this->needEditor();
        if (!ui) return;

        auto s = this->scan(ui, this->getId());
        auto& list = s.members.empty() ? s.triggers : s.members;
        if (list.empty()) {
            m_info->setString("Nothing in that group.");
            return;
        }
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

        auto layer = ui->m_editorLayer->m_objectLayer;
        layer->setScale(zoom);
        layer->setPosition({
            win.width / 2 - (minX + maxX) / 2 * zoom,
            win.height / 2 - (minY + maxY) / 2 * zoom
        });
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

    static ModMenuWindow* create() {
        auto ret = new ModMenuWindow();
        if (ret->init()) {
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
    if (auto w = ModMenuWindow::create()) w->show();
}

// ---------------------------------------------------------------
// The floating icon: drag it anywhere, tap it to open/close the menu.
// Its position is remembered. It survives scene changes, so it's
// there in the main menu, pause menu, editor, levels, everywhere.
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

        auto spr = CCSprite::createWithSpriteFrameName("GJ_button_01.png");
        spr->setScale(0.75f);
        auto size = spr->getScaledContentSize();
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
// Create the icon once (first time the main menu loads) and keep
// it alive across every scene change.
// ---------------------------------------------------------------
static FloatingIcon* s_icon = nullptr;

// defaults to ON if the setting doesn't exist, so the icon always shows
static bool iconWanted() {
    auto mod = Mod::get();
    return mod->hasSetting("show-group-button")
        ? mod->getSettingValue<bool>("show-group-button")
        : true;
}

// move the icon into whatever scene is now active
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
        s_icon->retain(); // we own it, so scene changes can't free it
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

// every scene change (menu, level, editor, pause...) carries the icon along
class $modify(IconDirector, CCDirector) {
    void willSwitchToScene(CCScene* scene) {
        CCDirector::willSwitchToScene(scene);
        ensureIcon(scene);
    }
};

class $modify(ModMenuMainLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        ensureIcon(CCDirector::get()->getRunningScene());
        return true;
    }
};
