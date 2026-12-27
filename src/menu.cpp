#include "shared.hpp"

// ---------------------------------------------------------------
// Retro desktop look: warm cream window, terracotta title bar,
// bevelled edges. Drawn in code, so no image files are needed.
// ---------------------------------------------------------------
namespace retro {
    static ccColor3B const CREAM  = {244, 240, 231};
    static ccColor3B const FACE   = {229, 223, 208};
    static ccColor3B const LIGHT  = {255, 253, 247};
    static ccColor3B const SHADE  = {146, 137, 122};
    static ccColor3B const INK    = {32, 28, 24};
    static ccColor3B const MUTED  = {104, 96, 86};
    static ccColor3B const ORANGE = {217, 108, 70};
    static ccColor3B const STRIPE = {196, 90, 56};
    static ccColor3B const PEACH  = {230, 176, 140};

    static void fill(CCNode* to, float x, float y, float w, float h, ccColor3B c, int z = 0) {
        auto r = CCLayerColor::create({c.r, c.g, c.b, 255}, w, h);
        r->setPosition({x, y});
        to->addChild(r, z);
    }

    // a box with a 3D edge: raised like a button, or sunken like a field
    static CCNode* box(float w, float h, ccColor3B face, bool sunken = false) {
        auto n = CCNode::create();
        n->setContentSize({w, h});
        n->setAnchorPoint({0.5f, 0.5f});
        auto top = sunken ? SHADE : LIGHT;
        auto bottom = sunken ? LIGHT : SHADE;
        fill(n, 0.f, 0.f, w, h, bottom);
        fill(n, 0.f, 1.5f, w - 1.5f, h - 1.5f, top);
        fill(n, 1.5f, 1.5f, w - 3.f, h - 3.f, face);
        return n;
    }

    static CCLabelBMFont* text(char const* str, float scale = 0.7f, ccColor3B c = INK) {
        auto l = CCLabelBMFont::create(str, "chatFont.fnt");
        l->setScale(scale);
        l->setColor(c);
        return l;
    }

    static void darkField(TextInput* in) {
        in->getBGSprite()->setColor({62, 54, 48});
        in->getBGSprite()->setOpacity(255);
    }

    // Text ending in ": ON" / ": OFF" shows as a checkbox, anything else as a button.
    // With asButton, a toggle stays a button and is pressed in while ON.
    class Button : public CCNode {
        bool m_asButton = false;
    public:
        static Button* create(char const* str, bool asButton = false) {
            auto ret = new Button();
            if (ret->init()) {
                ret->m_asButton = asButton;
                ret->setAnchorPoint({0.5f, 0.5f});
                ret->setString(str);
                ret->autorelease();
                return ret;
            }
            delete ret;
            return nullptr;
        }

        void setString(char const* str) {
            std::string t = str;
            bool const on = t.ends_with(": ON");
            bool const toggle = on || t.ends_with(": OFF");
            if (toggle) t.resize(t.rfind(": "));
            this->removeAllChildren();

            auto label = text(t.c_str());
            label->limitLabelWidth(toggle && !m_asButton ? 140.f : 158.f, 0.7f, 0.3f);
            float const lw = label->getScaledContentSize().width;
            float w, h;
            if (toggle && !m_asButton) {
                w = lw + 23.f;
                h = 18.f;
                label->setPosition({lw / 2, h / 2});
                auto b = box(16.f, 16.f, on ? PEACH : LIGHT, true);
                b->setPosition({w - 8.f, h / 2});
                this->addChild(b);
                if (on) {
                    auto d = CCDrawNode::create();
                    ccColor4F const ink = {0.13f, 0.11f, 0.09f, 1.f};
                    d->drawSegment({4.f, 4.f}, {12.f, 12.f}, 0.8f, ink);
                    d->drawSegment({4.f, 12.f}, {12.f, 4.f}, 0.8f, ink);
                    b->addChild(d, 1);
                }
            } else {
                w = std::max(22.f, lw + 16.f);
                h = 22.f;
                auto bg = box(w, h, on ? PEACH : FACE, on);
                bg->setPosition({w / 2, h / 2});
                this->addChild(bg);
                label->setPosition({w / 2, h / 2});
            }
            this->addChild(label, 2);
            this->setContentSize({w, h});

            // keep the touch area the same size as what is drawn
            if (auto item = typeinfo_cast<CCMenuItemSpriteExtra*>(this->getParent())) {
                item->setContentSize({w, h});
                this->setPosition({w / 2, h / 2});
            }
        }
    };

    // one entry of the side list; the open one gets a peach bar
    class TabLabel : public CCNode {
        CCNode* m_bar = nullptr;
        CCLabelBMFont* m_label = nullptr;
    public:
        static TabLabel* create(char const* name, float w) {
            auto ret = new TabLabel();
            if (ret->init()) {
                ret->setContentSize({w, 26.f});
                ret->setAnchorPoint({0.5f, 0.5f});
                ret->m_bar = box(w, 26.f, PEACH);
                ret->m_bar->setPosition({w / 2, 13.f});
                ret->addChild(ret->m_bar);
                ret->m_label = text(name, 0.75f, MUTED);
                ret->m_label->setPosition({w / 2, 13.f});
                ret->addChild(ret->m_label, 2);
                ret->autorelease();
                return ret;
            }
            delete ret;
            return nullptr;
        }

        void select(bool on) {
            m_bar->setVisible(on);
            m_label->setColor(on ? INK : MUTED);
        }
    };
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
    static constexpr float W = 500.f;
    static constexpr float H = 290.f;
    static constexpr float TAB_W = 112.f;
    static constexpr float CX = TAB_W / 2 + 3.f; // middle of the content panel

    struct Tab {
        std::string name;
        std::vector<CCNode*> nodes;
        retro::TabLabel* btn;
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
    retro::Button* m_trajSpr = nullptr;
    CCLabelBMFont* m_trajLenLbl = nullptr;
    bool m_dragging = false;
    CCPoint m_last = {0.f, 0.f};

    bool init(EditorUI* ui) {
        if (!Popup::init(W, H)) return false;
        m_ui = ui;
        s_instance = this;
        this->buildFrame();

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
        this->buildMacroTab();
        this->buildBasicsTab();
        this->selectTab(std::clamp(Mod::get()->getSavedValue<int>("last-tab", 0), 0, static_cast<int>(m_tabs.size()) - 1));
        return true;
    }

    // a closed window can outlive the tap (the popup holds a Ref), so forget it now
    void onClose(CCObject* sender) override {
        if (s_instance == this) s_instance = nullptr;
        Popup::onClose(sender);
    }

    void update(float) override {
        this->setOpacity(0);
    }

    ~ModMenuWindow() {
        if (s_instance == this) s_instance = nullptr;
    }

    // ---------- layout helpers ----------
    void buildFrame() {
        m_bgSprite->setVisible(false); // still used to measure the window
        m_closeBtn->setVisible(false);
        m_closeBtn->setEnabled(false);

        auto frame = retro::box(W, H, retro::FACE);
        m_mainLayer->addChildAtPosition(frame, Anchor::Center, {0.f, 0.f});
        frame->setZOrder(-10);

        // title bar with scan lines on the right
        float const barW = W - 10.f, barY = H - 34.f;
        retro::fill(frame, 5.f, barY, barW, 29.f, retro::ORANGE, 1);
        for (float y = barY + 3.f; y < barY + 27.f; y += 3.f)
            retro::fill(frame, W * 0.4f, y, W * 0.6f - 6.f, 1.f, retro::STRIPE, 2);

        // your own logo file if it is in the mod, else a little window icon
        if (auto logo = CCSprite::create("claude-spark.png"_spr)) {
            // cream tile, so the orange logo shows on the orange bar
            retro::fill(frame, 10.f, barY + 2.5f, 24.f, 24.f, retro::LIGHT, 3);
            logo->setScale(20.f / logo->getContentSize().height);
            logo->setPosition({22.f, barY + 14.5f});
            frame->addChild(logo, 4);
        } else {
            retro::fill(frame, 13.f, barY + 7.f, 17.f, 15.f, retro::LIGHT, 3);
            retro::fill(frame, 15.f, barY + 9.f, 13.f, 8.f, retro::ORANGE, 4);
        }

        auto title = retro::text("MOD MENU V11", 0.9f, retro::LIGHT);
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({38.f, barY + 14.5f});
        frame->addChild(title, 5);

        auto close = this->makeBtn("X", menu_selector(ModMenuWindow::onClose), 1.f);
        m_buttonMenu->addChildAtPosition(close, Anchor::Center, {W / 2 - 20.f, H / 2 - 19.5f});
    }

    // ---------- layout helpers ----------
    void addPanel(CCPoint center, CCSize size) {
        auto p = retro::box(size.width, size.height, retro::CREAM, true);
        m_mainLayer->addChildAtPosition(p, Anchor::Center, center);
        p->setZOrder(-8);
    }

    CCMenuItemSpriteExtra* addBtn(char const* text, CCPoint off, SEL_MenuHandler cb, float scale = 0.65f) {
        auto btn = this->makeBtn(text, cb, scale);
        m_buttonMenu->addChildAtPosition(btn, Anchor::Center, off);
        return btn;
    }

    int addTab(char const* name) {
        int i = static_cast<int>(m_tabs.size());
        auto spr = retro::TabLabel::create(name, TAB_W - 8.f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(ModMenuWindow::onTab));
        btn->setTag(i);
        m_buttonMenu->addChildAtPosition(
            btn, Anchor::Center, {-W / 2 + 8.f + TAB_W / 2, 74.f - i * 29.f}
        );
        m_tabs.push_back({name, {}, spr});
        return i;
    }

    void selectTab(int index) {
        Mod::get()->setSavedValue<int>("last-tab", index);
        for (int t = 0; t < static_cast<int>(m_tabs.size()); t++) {
            bool on = (t == index);
            for (auto n : m_tabs[t].nodes) n->setVisible(on);
            m_tabs[t].btn->select(on);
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
        float cx = CX;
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

        label->setScale(0.65f);
        label->setColor(retro::INK);
        retro::darkField(in);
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

    CCMenuItemSpriteExtra* makeBtn(char const* text, SEL_MenuHandler cb, float) {
        auto spr = retro::Button::create(text);
        return CCMenuItemSpriteExtra::create(spr, this, cb);
    }

    void buildGroupsTab() {
        int g = this->addTab("Groups");
        auto reg = [&](CCNode* n) { m_tabs[g].nodes.push_back(n); };
        float cx = CX; // centre of the content panel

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
        m_info->setColor(retro::INK);
        retro::darkField(m_input);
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
        float cx = CX;

        auto prev = this->makeBtn("<", menu_selector(ModMenuWindow::onPrevPage), 0.5f);
        auto next = this->makeBtn(">", menu_selector(ModMenuWindow::onNextPage), 0.5f);
        m_pageLabel = retro::text("");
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

        float cx = CX, rowW = 300.f, rowH = 24.f;
        for (int i = 0; i < ROWS; i++) {
            int idx = m_page * ROWS + i;
            if (idx >= total) break;
            int gid = m_groupList[idx].first;
            auto const& info = m_groupList[idx].second;

            auto node = CCNode::create();
            node->setContentSize({rowW, rowH});
            node->setAnchorPoint({0.5f, 0.5f});

            auto bg = retro::box(rowW, rowH, retro::LIGHT);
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
            cnt->setColor(retro::INK);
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
            trl->setColor(retro::INK);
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
        float cx = CX;

        auto tog = this->makeBtn(g_trajOn ? "Trajectory: ON" : "Trajectory: OFF",
            menu_selector(ModMenuWindow::onTrajToggle), 0.6f);
        m_trajSpr = static_cast<retro::Button*>(tog->getNormalImage());
        m_buttonMenu->addChildAtPosition(tog, Anchor::Center, {cx, 66.f});
        reg(tog);


        auto note = CCLabelBMFont::create(
            "Green: keep holding  Red: let go\nLine stops at the screen edge.\nFollows the game's step size.", "chatFont.fnt"
        );
        note->setScale(0.65f);
        note->setColor(retro::INK);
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
        float cx = CX;
        // 6 toggles: Player, Inner, Trail, Blocks, Infinite Trail, Optimize
        for (int i = 0; i < HB_COUNT; i++) {
            auto btn = this->makeBtn(hbText(i).c_str(), menu_selector(ModMenuWindow::onHbToggle), 0.5f);
            btn->setTag(i);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {cx, 82.f - i * 20.f});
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
        relabel(sender, hbText(i).c_str());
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

    // ---------- the "Macro" tab ----------
    TextInput* m_macroName = nullptr;
    TextInput* m_tpsIn = nullptr;

    void checkTps() {
        if (tpsctl::get() != 240 && !tpsctl::apply(true)) {
            tpsctl::set(240);
            m_tpsIn->setString("240");
            macro::say("TPS failed: turn off other TPS mods and restart");
        }
    }
    void onTps(CCObject* sender) {
        tpsctl::set(tpsctl::get() + sender->getTag());
        m_tpsIn->setString(std::to_string(tpsctl::get()));
        this->checkTps();
    }
    bool m_confirmDelete = false;

    static char const* recordText() { return macro::recording ? "Stop and Save" : "Record"; }
    static char const* playText() { return macro::replaying ? "Stop Playing" : "Play"; }

    void buildMacroTab() {
        int t = this->addTab("Macro");
        float cx = CX;
        macro::migrate();
        m_tpsIn = this->numberRow(t, 88.f, retro::text(fmt::format("Real TPS\n{}", macro::tps).c_str()), tpsctl::get(),
            menu_selector(ModMenuWindow::onTps), 60, [this](int v) {
                tpsctl::set(v);
                this->checkTps();
            });
        m_tpsIn->setMaxCharCount(7);
        m_macroName = TextInput::create(170.f, "name");
        m_macroName->setScale(0.75f);
        retro::darkField(m_macroName);
        // the "Name" preset drops typed numbers, so list what is allowed
        m_macroName->setFilter("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-");
        m_macroName->setMaxCharCount(20);
        m_macroName->setString(macro::name);
        m_macroName->setCallback([this](std::string const& s) {
            m_confirmDelete = false; // a different name needs its own confirmation
            if (!s.empty()) macro::name = s;
        });
        m_mainLayer->addChildAtPosition(m_macroName, Anchor::Center, {cx, 62.f});
        m_tabs[t].nodes.push_back(m_macroName);
        auto add = [&](char const* text, SEL_MenuHandler cb, float x, float y) {
            auto btn = this->makeBtn(text, cb, 0.6f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, y});
            m_tabs[t].nodes.push_back(btn);
        };
        add("<", menu_selector(ModMenuWindow::onMacroPrev), cx - 110.f, 62.f);
        add(">", menu_selector(ModMenuWindow::onMacroNext), cx + 110.f, 62.f);
        add(recordText(), menu_selector(ModMenuWindow::onMacroRecord), cx - 60.f, 36.f);
        add(playText(), menu_selector(ModMenuWindow::onMacroPlay), cx + 60.f, 36.f);
        add("New", menu_selector(ModMenuWindow::onMacroNew), cx - 55.f, 10.f);
        add("Delete", menu_selector(ModMenuWindow::onMacroDelete), cx + 55.f, 10.f);

        auto speedLbl = retro::text("Speedhack");
        m_mainLayer->addChildAtPosition(speedLbl, Anchor::Center, {cx - 55.f, -16.f});
        m_tabs[t].nodes.push_back(speedLbl);
        auto speedIn = TextInput::create(80.f, "1.0");
        speedIn->setScale(0.65f);
        retro::darkField(speedIn);
        speedIn->setFilter("0123456789.");
        speedIn->setMaxCharCount(20);
        speedIn->setString(fmt::format("{}", g_speed));
        speedIn->setCallback([](std::string const& s) {
            float const v = std::strtof(s.c_str(), nullptr);
            if (v <= 0.f) return; // still typing, e.g. "0."
            g_speed = v;
            Mod::get()->setSavedValue<double>("speedhack", g_speed);
        });
        m_mainLayer->addChildAtPosition(speedIn, Anchor::Center, {cx + 35.f, -16.f});
        m_tabs[t].nodes.push_back(speedIn);
        auto pair = [&](char const* text, SEL_MenuHandler cb, float x) {
            auto btn = this->makeBtn(text, cb, 0.5f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, -42.f});
            m_tabs[t].nodes.push_back(btn);
        };
        pair(stepperText(), menu_selector(ModMenuWindow::onStepper), cx - 75.f);
        pair(musicText(), menu_selector(ModMenuWindow::onMusic), cx + 75.f);
        for (int i = 0; i < 2; i++) {
            auto btn = this->makeBtn(noclipText(i).c_str(), menu_selector(ModMenuWindow::onNoclip), 0.5f);
            btn->setTag(i);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {i ? cx + 75.f : cx - 75.f, -68.f});
            m_tabs[t].nodes.push_back(btn);
        }

        auto stepsLbl = retro::text("Steps per click");
        m_mainLayer->addChildAtPosition(stepsLbl, Anchor::Center, {cx - 55.f, -94.f});
        m_tabs[t].nodes.push_back(stepsLbl);
        auto stepsIn = TextInput::create(80.f, "1");
        stepsIn->setScale(0.65f);
        retro::darkField(stepsIn);
        stepsIn->setCommonFilter(CommonFilter::Uint);
        stepsIn->setMaxCharCount(9);
        stepsIn->setString(std::to_string(g_stepCount));
        stepsIn->setCallback([](std::string const& s) {
            int const v = std::atoi(s.c_str());
            if (v <= 0) return;
            g_stepCount = v;
            Mod::get()->setSavedValue<int>("step-count", v);
        });
        m_mainLayer->addChildAtPosition(stepsIn, Anchor::Center, {cx + 55.f, -94.f});
        m_tabs[t].nodes.push_back(stepsIn);

        auto holdLbl = retro::text("Hold speed /s");
        m_mainLayer->addChildAtPosition(holdLbl, Anchor::Center, {cx - 55.f, -120.f});
        m_tabs[t].nodes.push_back(holdLbl);
        auto holdIn = TextInput::create(80.f, "10");
        holdIn->setScale(0.65f);
        retro::darkField(holdIn);
        holdIn->setCommonFilter(CommonFilter::Uint);
        holdIn->setMaxCharCount(4);
        holdIn->setString(std::to_string(g_holdRate));
        holdIn->setCallback([](std::string const& s) {
            int const v = std::atoi(s.c_str());
            if (v <= 0) return;
            g_holdRate = std::min(v, 1000);
            Mod::get()->setSavedValue<int>("hold-rate", g_holdRate);
        });
        m_mainLayer->addChildAtPosition(holdIn, Anchor::Center, {cx + 55.f, -120.f});
        m_tabs[t].nodes.push_back(holdIn);
    }

    static char const* stepperText() { return g_stepper ? "Frame Stepper: ON" : "Frame Stepper: OFF"; }
    static char const* musicText() { return hbGet("practice-music") ? "Practice Music: ON" : "Practice Music: OFF"; }
    void onMusic(CCObject* sender) {
        Mod::get()->setSavedValue<bool>("practice-music", !hbGet("practice-music"));
        relabel(sender, musicText());
        if (PlayLayer::get()) macro::say("Restart the level to hear the change");
    }
    void onStepper(CCObject* sender) {
        g_stepper = !g_stepper;
        g_frozen = g_stepper;
        g_stepsLeft = 0;
        relabel(sender, stepperText());
    }

    void stepMacro(int by) {
        auto all = macro::slots();
        int const n = static_cast<int>(all.size());
        auto it = std::find(all.begin(), all.end(), macro::name);
        int i = it == all.end() ? 0 : (static_cast<int>(it - all.begin()) + by + n) % n;
        macro::name = all[i];
        m_macroName->setString(macro::name);
        m_confirmDelete = false;
        macro::say(macro::name + (macro::exists(macro::name) ? " (saved)" : " (empty)"));
    }
    void onMacroNew(CCObject*) {
        if (macro::recording) return macro::say("Stop recording first");
        macro::name = macro::freeName();
        m_macroName->setString(macro::name);
        m_confirmDelete = false;
        macro::say(macro::name + " is ready. Tap Record");
    }
    void onMacroPrev(CCObject*) { this->stepMacro(-1); }
    void onMacroNext(CCObject*) { this->stepMacro(1); }
    void onMacroRecord(CCObject* sender) {
        macro::record();
        relabel(sender, recordText());
    }
    void onMacroPlay(CCObject* sender) {
        macro::play();
        relabel(sender, playText());
    }
    void onMacroDelete(CCObject*) {
        m_confirmDelete = !m_confirmDelete;
        if (m_confirmDelete) return macro::say("Tap Delete again to delete " + macro::name);
        macro::remove();
    }

    // ---------- the "Basics" tab (hooks are in basics.cpp) ----------
    static constexpr char const* BASIC_KEYS[] = {"no-mirror", "no-hide", "show-triggers", "copy-level"};
    static constexpr char const* BASIC_NAMES[] = {"No Mirror", "No Hide Trigger", "Show Triggers", "Copy Level"};

    static std::string basicText(int i) {
        return fmt::format("{}: {}", BASIC_NAMES[i], hbGet(BASIC_KEYS[i]) ? "ON" : "OFF");
    }

    void buildBasicsTab() {
        int t = this->addTab("Basics");
        float const left = CX - 88.f, right = CX + 88.f;
        auto add = [&](char const* text, SEL_MenuHandler cb, float x, float y) {
            auto btn = this->makeBtn(text, cb, 0.5f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, y});
            m_tabs[t].nodes.push_back(btn);
            return btn;
        };
        for (int i = 0; i < 4; i++)
            add(basicText(i).c_str(), menu_selector(ModMenuWindow::onBasic),
                i % 2 ? right : left, 70.f - (i / 2) * 36.f)->setTag(i);
        add(permanentText(), menu_selector(ModMenuWindow::onPermanent), CX, -2.f);

        // three buttons spread along one row, measured before they are placed
        auto editSpr = retro::Button::create(editText(), true);
        auto width = [](char const* str) { return retro::Button::create(str)->getContentSize().width; };
        auto xs = rowX({width("Instant Complete"), width("Uncomplete"), width("Edit Level")}, 10.f, CX);
        add("Instant Complete", menu_selector(ModMenuWindow::onComplete), xs[0], -56.f);
        add("Uncomplete", menu_selector(ModMenuWindow::onUncomplete), xs[1], -56.f);
        auto edit = CCMenuItemSpriteExtra::create(editSpr, this, menu_selector(ModMenuWindow::onEditLevel));
        m_buttonMenu->addChildAtPosition(edit, Anchor::Center, {xs[2], -56.f});
        m_tabs[t].nodes.push_back(edit);
    }

    static char const* editText() { return editmode::on() ? "Edit Level: ON" : "Edit Level: OFF"; }

    void onEditLevel(CCObject* sender) {
        editmode::toggle(currentLevel());
        relabel(sender, editText());
        if (!PlayLayer::get()) return;
        macro::say(editmode::on() ? "Pause to find the edit button"
                                  : "Edits reset. Reopen the level");
    }

    static char const* permanentText() {
        return hbGet("edit-permanent") ? "My Edits: ON" : "My Edits: OFF";
    }

    void onPermanent(CCObject* sender) {
        editmode::togglePermanent();
        relabel(sender, permanentText());
    }

    void onBasic(CCObject* sender) {
        int const i = static_cast<CCNode*>(sender)->getTag();
        bool const on = !hbGet(BASIC_KEYS[i]);
        Mod::get()->setSavedValue<bool>(BASIC_KEYS[i], on);
        relabel(sender, basicText(i).c_str());
        if (i != 3) return;
        if (!on) restoreCopyPasswords();
        macro::say("Reopen the level page to see it");
    }

    static std::string noclipText(int i) {
        return fmt::format("Noclip P{}: {}", i + 1, noclipMode() & (1 << i) ? "ON" : "OFF");
    }

    void onNoclip(CCObject* sender) {
        int const i = static_cast<CCNode*>(sender)->getTag();
        char const* key = i ? "noclip-p2" : "noclip-p1";
        Mod::get()->setSavedValue<bool>(key, !hbGet(key));
        relabel(sender, noclipText(i).c_str());
    }

    // the level being played, or else the one whose page is open
    static GJGameLevel* currentLevel() {
        if (auto pl = PlayLayer::get()) return pl->m_level;
        auto scene = CCDirector::get()->getRunningScene();
        auto page = scene ? scene->getChildByType<LevelInfoLayer>(0) : nullptr;
        return page ? page->m_level : nullptr;
    }

    // progress from before Instant Complete, so Uncomplete can put it back
    static std::string beforeKey(GJGameLevel* level) {
        return fmt::format("before-{}-{}", static_cast<int>(level->m_levelType),
            static_cast<int>(level->m_levelID));
    }

    static void setProgress(GJGameLevel* level, int percent) {
        level->m_normalPercent = percent;
        level->m_newNormalPercent2 = percent;
        level->m_orbCompletion = percent;
        if (level->m_levelType == GJLevelType::Saved) GameLevelManager::sharedState()->saveLevel(level);
    }

    // written straight into the save: the game may not count a skipped run itself
    static void saveCompletion(GJGameLevel* level) {
        auto stats = GameStatsManager::sharedState();
        if (static_cast<int>(level->m_stars) > 0) stats->completedStarLevel(level);
        if (static_cast<int>(level->m_demon) > 0) stats->completedDemonLevel(level);
        stats->completedLevel(level);
        setProgress(level, 100);
    }

    void onComplete(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return macro::say("Open a level first");
        if (pl->m_isPaused) return macro::say("Resume the level first");
        if (pl->m_hasCompletedLevel) return;
        g_frozen = false;
        g_stepsLeft = 0;
        recorder::taint(); // not a real run, don't learn a route from it
        Ref<GJGameLevel> level = pl->m_level;
        int const before = static_cast<int>(level->m_normalPercent);
        if (before < 100) Mod::get()->setSavedValue<int>(beforeKey(level), before);
        this->closeWindow();
        pl->levelComplete();
        // editor and StartPos tests aren't the real level
        if (level->m_levelType != GJLevelType::Editor) saveCompletion(level);
    }

    void onUncomplete(CCObject*) {
        Ref<GJGameLevel> level = currentLevel();
        if (!level) return macro::say("Open the level or its page first");
        geode::createQuickPopup(
            "Uncomplete?", "Remove this level's <cy>completion</c> and progress?",
            "Cancel", "Uncomplete",
            [level](auto, bool yes) {
                if (!yes) return;
                int const before = Mod::get()->getSavedValue<int>(beforeKey(level), 0);
                GameStatsManager::sharedState()->uncompleteLevel(level);
                setProgress(level, before);
                Mod::get()->setSavedValue<int>(beforeKey(level), 0);
                macro::say(fmt::format("Progress is now {}%. Reopen the page", before));
            }
        );
    }

    // ---------- the "Pathfinder" tab ----------
    TextInput* m_speedIn = nullptr;

    static char const* trackText() {
        return hbGet("pf-on") ? "Tracker: ON" : "Tracker: OFF";
    }

    static char const* wholeText() {
        return Mod::get()->getSettingValue<bool>("tree-whole-level") ? "Whole Level: ON" : "Whole Level: OFF";
    }

    static void relabel(CCObject* sender, char const* text) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        static_cast<retro::Button*>(btn->getNormalImage())->setString(text);
    }

    CCMenuItemSpriteExtra* m_botBtn = nullptr;
    CCMenuItemSpriteExtra* m_treeBtn = nullptr;

    // turning one bot on turns the other off, so update both labels
    void refreshBots() {
        relabel(m_botBtn, bot::text());
        relabel(m_treeBtn, tree::text());
    }

    void buildPathTab() {
        int t = this->addTab("Pathfinder");
        float cx = CX, left = cx - 88.f, right = cx + 88.f;
        auto add = [&](char const* text, SEL_MenuHandler cb, float x, float y) {
            auto btn = this->makeBtn(text, cb, 0.5f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, y});
            m_tabs[t].nodes.push_back(btn);
            return btn;
        };
        m_botBtn = add(bot::text(), menu_selector(ModMenuWindow::onBot), left, 72.f);
        m_treeBtn = add(tree::text(), menu_selector(ModMenuWindow::onTree), right, 72.f);
        auto label = CCLabelBMFont::create("Speed (1-20)", "chatFont.fnt");
        m_speedIn = this->numberRow(t, 42.f, label, bot::speed(),
            menu_selector(ModMenuWindow::onSpeed), 1, [](int v) {
                bot::setSpeed(v);
            });
        add(bot::methodText(), menu_selector(ModMenuWindow::onMethod), left, 12.f);
        add(bot::boostText(), menu_selector(ModMenuWindow::onBoost), right, 12.f);
        add(bot::spreadText(), menu_selector(ModMenuWindow::onSpread), left, -16.f);
        add(bot::swarmText(), menu_selector(ModMenuWindow::onSwarm), right, -16.f);
        add(trackText(), menu_selector(ModMenuWindow::onTracker), left, -44.f);
        add("Drift Test", menu_selector(ModMenuWindow::onDriftTest), right, -44.f);
        add(wholeText(), menu_selector(ModMenuWindow::onWhole), left, -72.f);
        add("Copy Learned", menu_selector(ModMenuWindow::onCopyLearned), right, -72.f);
    }

    void onTree(CCObject*) {
        auto pl = PlayLayer::get();
        if (platformer::isOn() || (pl && pl->m_level && pl->m_level->isPlatformer())) platformer::toggle();
        else tree::toggle();
        this->refreshBots();
    }

    // applies the next time Tree Search is started
    void onWhole(CCObject* sender) {
        bool const on = Mod::get()->getSettingValue<bool>("tree-whole-level");
        Mod::get()->setSettingValue<bool>("tree-whole-level", !on);
        relabel(sender, wholeText());
    }

    void onDriftTest(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl || !pl->m_player1 || pl->m_player1->m_isDead || bot::isOn() ||
            pl->m_gameState.m_isDualMode) {
            Notification::create("Play a level, bot off, not in dual", NotificationIcon::Info, 2.f)->show();
            return;
        }
        auto text = driftTest(pl);
        utils::clipboard::write(text);
        FLAlertLayer::create("Drift Test", text, "OK")->show();
    }

    void onCopyLearned(CCObject*) {
        auto text = learnedText() + learned::bakeText(PlayLayer::get());
        if (text.empty()) {
            Notification::create("Nothing learned yet", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        utils::clipboard::write(text);
        Notification::create("Learned data copied", NotificationIcon::Success, 1.5f)->show();
    }

    void onTracker(CCObject* sender) {
        Mod::get()->setSavedValue<bool>("pf-on", !hbGet("pf-on"));
        relabel(sender, trackText());
    }

    void onBot(CCObject*) {
        auto pl = PlayLayer::get();
        if (platformer::isOn() || (pl && pl->m_level && pl->m_level->isPlatformer())) platformer::toggle();
        else bot::toggle();
        this->refreshBots();
    }

    void onSpeed(CCObject* sender) {
        bot::setSpeed(bot::speed() + static_cast<CCNode*>(sender)->getTag());
        m_speedIn->setString(std::to_string(bot::speed()));
    }

    void onMethod(CCObject* sender) {
        bot::toggleMethod();
        relabel(sender, bot::methodText());
    }

    void onSwarm(CCObject* sender) {
        bot::toggleSwarm();
        relabel(sender, bot::swarmText());
    }

    void onSpread(CCObject* sender) {
        bot::toggleSpread();
        relabel(sender, bot::spreadText());
    }

    void onBoost(CCObject* sender) {
        bot::toggleBoost();
        relabel(sender, bot::boostText());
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

        auto spr = retro::box(40.f, 28.f, retro::ORANGE);
        auto size = spr->getContentSize();
        this->setContentSize(size);
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({0.5f, 0.5f});
        spr->setPosition({size.width / 2, size.height / 2});
        this->addChild(spr);

        auto lbl = retro::text("Mod", 0.75f, retro::LIGHT);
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
// The setting only hides it in the editor: it is the only way to open the menu
static bool iconWanted(CCNode* scene) {
    auto mod = Mod::get();
    if (!mod->hasSetting("show-group-button") || mod->getSettingValue<bool>("show-group-button")) return true;
    return !scene || !scene->getChildByType<LevelEditorLayer>(0);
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
            listenForSettingChanges<bool>("show-group-button", [](bool) {
                if (s_icon) s_icon->setVisible(iconWanted(s_icon->getParent()));
            });
        }
    }
    s_icon->setVisible(iconWanted(scene));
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
