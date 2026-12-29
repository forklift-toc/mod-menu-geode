#include <Geode/ui/OverlayManager.hpp>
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

    using Stops = std::vector<std::pair<float, ccColor3B>>; // position from the top, colour

    static ccColor3B mix(Stops const& s, float t) {
        for (size_t i = 1; i < s.size(); i++) {
            if (t > s[i].first) continue;
            float const k = std::clamp((t - s[i - 1].first) / (s[i].first - s[i - 1].first), 0.f, 1.f);
            auto const& a = s[i - 1].second;
            auto const& b = s[i].second;
            return {static_cast<GLubyte>(a.r + (b.r - a.r) * k),
                    static_cast<GLubyte>(a.g + (b.g - a.g) * k),
                    static_cast<GLubyte>(a.b + (b.b - a.b) * k)};
        }
        return s.back().second;
    }

    // Shapes are painted pixel by pixel into one picture, with their own smooth
    // edges, so there are no seams, stripes or spikes.
    struct Canvas {
        static constexpr float SS = 3.f; // pixels per game unit
        float w, h, pad;
        int pw, ph;
        std::vector<unsigned char> px; // RGBA, top row first

        Canvas(float w, float h, float pad)
            : w(w), h(h), pad(pad),
              pw(static_cast<int>(std::ceil((w + pad * 2) * SS))),
              ph(static_cast<int>(std::ceil((h + pad * 2) * SS))),
              px(static_cast<size_t>(pw) * ph * 4, 0) {}

        CCSprite* sprite() const {
            auto tex = new CCTexture2D();
            tex->initWithData(px.data(), kCCTexture2DPixelFormat_RGBA8888, pw, ph,
                              CCSize(static_cast<float>(pw), static_cast<float>(ph)));
            tex->autorelease();
            auto spr = CCSprite::createWithTexture(tex);
            spr->setBlendFunc({GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
            auto const size = spr->getContentSize();
            spr->setScaleX(pw / SS / size.width);
            spr->setScaleY(ph / SS / size.height);
            spr->setAnchorPoint({0.f, 0.f});
            spr->setPosition({-pad, -pad});
            return spr;
        }
    };

    // rounded rectangle; colour follows the stops, strength can fade downwards
    static void round(Canvas& c, float x, float y, float w, float h, float rTop, float rBottom,
                      Stops const& stops, float alpha = 1.f, float alphaBottom = -1.f) {
        float const SS = Canvas::SS;
        if (alphaBottom < 0.f) alphaBottom = alpha;
        int const x0 = std::max(0, static_cast<int>(std::floor((x + c.pad) * SS)) - 1);
        int const x1 = std::min(c.pw, static_cast<int>(std::ceil((x + w + c.pad) * SS)) + 1);
        int const y0 = std::max(0, c.ph - static_cast<int>(std::ceil((y + h + c.pad) * SS)) - 1);
        int const y1 = std::min(c.ph, c.ph - static_cast<int>(std::floor((y + c.pad) * SS)) + 1);
        float const hw = w / 2, hh = h / 2, mx = x + hw, my = y + hh;
        for (int j = y0; j < y1; j++) {
            float const uy = (c.ph - j - 0.5f) / SS - c.pad;
            float const t = std::clamp(1.f - (uy - y) / h, 0.f, 1.f);
            auto const col = mix(stops, t);
            float const rowAlpha = alpha + (alphaBottom - alpha) * t;
            float const r = std::min(uy > my ? rTop : rBottom, std::min(hw, hh));
            float const qy = std::abs(uy - my) - (hh - r);
            for (int i = x0; i < x1; i++) {
                float const ux = (i + 0.5f) / SS - c.pad;
                float const qx = std::abs(ux - mx) - (hw - r);
                float const ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
                float const dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - r;
                float const a = std::clamp(0.5f - dist * SS, 0.f, 1.f) * rowAlpha;
                if (a <= 0.f) continue;
                unsigned char* p = &c.px[(static_cast<size_t>(j) * c.pw + i) * 4];
                float const under = p[3] / 255.f * (1.f - a);
                float const out = a + under;
                p[0] = static_cast<unsigned char>((col.r * a + p[0] * under) / out + 0.5f);
                p[1] = static_cast<unsigned char>((col.g * a + p[1] * under) / out + 0.5f);
                p[2] = static_cast<unsigned char>((col.b * a + p[2] * under) / out + 0.5f);
                p[3] = static_cast<unsigned char>(out * 255.f + 0.5f);
            }
        }
    }

    static Stops solid(ccColor3B c) { return {{0.f, c}, {1.f, c}}; }
    static Stops const ORANGE_GEL = {{0.f, {246, 162, 124}}, {0.5f, {217, 103, 63}}, {1.f, {238, 138, 92}}};
    static Stops const CREAM_GEL = {{0.f, {255, 253, 248}}, {1.f, {229, 223, 208}}};
    static Stops const CHROME = {{0.f, {253, 253, 252}}, {0.45f, {214, 211, 204}},
                                 {0.55f, {238, 236, 231}}, {1.f, {185, 181, 171}}};
    static ccColor3B const EDGE = {183, 173, 155};
    static ccColor3B const SHADOW = {60, 40, 20};

    // glossy pill when raised, flat pressed field when sunken
    static CCNode* box(float w, float h, ccColor3B face, bool sunken = false) {
        auto n = CCNode::create();
        n->setContentSize({w, h});
        n->setAnchorPoint({0.5f, 0.5f});
        Canvas d(w, h, 3.f);
        bool const on = face.r == PEACH.r && face.g == PEACH.g && face.b == PEACH.b;
        float const r = std::min(sunken ? 5.f : 11.f, h / 2);
        if (sunken) {
            round(d, 0.f, 0.f, w, h, r, r, solid(EDGE));
            round(d, 1.f, 1.f, w - 2.f, h - 2.f, r - 1.f, r - 1.f, solid(face));
        } else {
            round(d, 0.f, -2.f, w, h, r, r, solid(SHADOW), 0.28f);
            round(d, 0.f, 0.f, w, h, r, r, solid(on ? ccColor3B{184, 90, 56} : EDGE));
            round(d, 1.f, 1.f, w - 2.f, h - 2.f, r - 1.f, r - 1.f, on ? ORANGE_GEL : CREAM_GEL);
            float const gr = std::min(5.f, h * 0.2f);
            round(d, 4.f, h * 0.5f, w - 8.f, h * 0.5f - 1.5f, gr, gr,
                  solid({255, 255, 255}), on ? 0.35f : 0.8f, 0.f);
        }
        n->addChild(d.sprite());
        return n;
    }

    static CCLabelBMFont* text(char const* str, float scale = 0.7f, ccColor3B c = INK) {
        auto l = CCLabelBMFont::create(str, "chatFont.fnt");
        l->setScale(scale);
        l->setColor(c);
        return l;
    }

    static void darkField(TextInput* in) {
        in->getBGSprite()->setColor({255, 253, 248});
        in->getBGSprite()->setOpacity(255);
        in->setTextColor({INK.r, INK.g, INK.b, 255});
        in->setPlaceholderColor({MUTED.r, MUTED.g, MUTED.b, 255});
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
                h = 24.f;
                label->setPosition({lw / 2, h / 2});
                auto b = box(16.f, 16.f, LIGHT, true);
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
                if (on) label->setColor(LIGHT);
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
                ret->setContentSize({w, 24.f});
                ret->setAnchorPoint({0.5f, 0.5f});
                ret->m_bar = box(w, 24.f, PEACH);
                ret->m_bar->setPosition({w / 2, 12.f});
                ret->addChild(ret->m_bar);
                ret->m_label = text(name, 0.72f, INK);
                ret->m_label->setPosition({w / 2, 12.f});
                ret->addChild(ret->m_label, 2);
                ret->autorelease();
                return ret;
            }
            delete ret;
            return nullptr;
        }

        void select(bool on) {
            m_bar->setVisible(on);
            m_label->setColor(on ? LIGHT : INK);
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
    static constexpr float H = 266.f;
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
        if (m_closing) return;
        m_closing = true;
        m_dragging = false;
        m_buttonMenu->setEnabled(false);
        // if dragged, shrink towards the corner where the window is now
        m_rest = m_mainLayer->getPosition();
        this->zoomTo(SMALL, 0.1f, CCCallFunc::create(this, callfunc_selector(ModMenuWindow::finishClose)));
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

        auto frame = CCNode::create();
        frame->setContentSize({W, H});
        frame->setAnchorPoint({0.5f, 0.5f});
        m_mainLayer->addChildAtPosition(frame, Anchor::Center, {0.f, 0.f});
        frame->setZOrder(-10);

        retro::Canvas d(W, H, 12.f);
        // soft shadow under the whole window
        for (int i = 1; i <= 4; i++)
            retro::round(d, -i * 1.f, -3.f - i * 1.5f, W + i * 2.f, H, 12.f + i, 12.f + i,
                         retro::solid(retro::SHADOW), 0.09f);
        // chrome rim
        retro::round(d, 0.f, 0.f, W, H, 12.f, 12.f, retro::solid({143, 138, 128}));
        retro::round(d, 1.f, 1.f, W - 2.f, H - 2.f, 11.f, 11.f, retro::CHROME);
        // glassy title bar
        retro::round(d, 1.f, H - 32.f, W - 2.f, 31.f, 11.f, 0.f, retro::ORANGE_GEL);
        retro::round(d, 3.f, H - 24.f, W - 6.f, 21.f, 9.f, 0.f, retro::solid({255, 255, 255}), 0.35f, 0.f);
        frame->addChild(d.sprite());

        auto title = retro::text("Mod Menu V11", 0.9f, retro::LIGHT);
        title->setAnchorPoint({0.f, 0.5f});
        title->setPosition({14.f, H - 16.f});
        frame->addChild(title, 5);

        auto close = this->makeBtn("X", menu_selector(ModMenuWindow::onClose), 1.f);
        m_buttonMenu->addChildAtPosition(close, Anchor::Center, {W / 2 - 19.f, H / 2 - 16.f});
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
            btn, Anchor::Center, {-W / 2 + 8.f + TAB_W / 2, 70.f - i * 27.f}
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
    // rows are pulled towards the panel centre for a slightly compact look
    static constexpr float rowY(float y) { return -14.f + (y + 14.f) * 0.88f; }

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
        m_mainLayer->addChildAtPosition(label, Anchor::Center, {cx - 90.f, rowY(y)});
        m_buttonMenu->addChildAtPosition(minus, Anchor::Center, {cx - 10.f, rowY(y)});
        m_mainLayer->addChildAtPosition(in, Anchor::Center, {cx + 40.f, rowY(y)});
        m_buttonMenu->addChildAtPosition(plus, Anchor::Center, {cx + 90.f, rowY(y)});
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
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {xs[0], rowY(62.f)});
        m_buttonMenu->addChildAtPosition(view, Anchor::Center, {xs[1], rowY(62.f)});
        m_buttonMenu->addChildAtPosition(used, Anchor::Center, {xs[2], rowY(62.f)});
        reg(m_input); reg(view); reg(used);

        m_info = CCLabelBMFont::create(
            m_ui ? "Type a group ID and tap View.\nLeave it empty for the whole level."
                 : "Open the level editor\nto use group tools.",
            "chatFont.fnt"
        );
        m_info->setScale(0.75f);
        m_info->setColor(retro::INK);
        retro::darkField(m_input);
        m_mainLayer->addChildAtPosition(m_info, Anchor::Center, {cx, rowY(0.f)});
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
        m_buttonMenu->addChildAtPosition(bo, Anchor::Center, {bx[0], rowY(-75.f)});
        m_buttonMenu->addChildAtPosition(bt, Anchor::Center, {bx[1], rowY(-75.f)});
        m_buttonMenu->addChildAtPosition(bg, Anchor::Center, {bx[2], rowY(-75.f)});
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
        m_buttonMenu->addChildAtPosition(prev, Anchor::Center, {cx - 95.f, rowY(-92.f)});
        m_buttonMenu->addChildAtPosition(next, Anchor::Center, {cx + 95.f, rowY(-92.f)});
        m_mainLayer->addChildAtPosition(m_pageLabel, Anchor::Center, {cx, rowY(-92.f)});
        reg(prev); reg(next); reg(m_pageLabel);

        auto free = this->makeBtn("Next Free Group", menu_selector(ModMenuWindow::onNextFree), 0.45f);
        m_buttonMenu->addChildAtPosition(free, Anchor::Center, {cx, rowY(-73.f)});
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
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {cx, rowY(62.f - i * 28.f)});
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
        m_buttonMenu->addChildAtPosition(tog, Anchor::Center, {cx, rowY(50.f)});
        reg(tog);


        auto note = CCLabelBMFont::create(
            "Green: keep holding  Red: let go\nLine stops at the screen edge.\nFollows the game's step size.", "chatFont.fnt"
        );
        note->setScale(0.65f);
        note->setColor(retro::INK);
        m_mainLayer->addChildAtPosition(note, Anchor::Center, {cx, rowY(-14.f)});
        reg(note);

        m_trajLenLbl = CCLabelBMFont::create(lenText().c_str(), "chatFont.fnt");
        m_trajIn = this->numberRow(t, -74.f, m_trajLenLbl, g_trajLen,
            menu_selector(ModMenuWindow::onTrajLen), 30, [this](int v) {
                g_trajLen = std::max(v, 30);
                Mod::get()->setSavedValue<int>("traj-len", g_trajLen);
                m_trajLenLbl->setString(lenText().c_str());
            });
        m_trajIn->setMaxCharCount(9);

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
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {i % 2 ? cx + 88.f : cx - 88.f, rowY(74.f - (i / 2) * 32.f)});
            reg(btn);
        }
        m_hbLenLbl = CCLabelBMFont::create(hbLenText().c_str(), "chatFont.fnt");
        m_hbLenIn = this->numberRow(t, -62.f, m_hbLenLbl, hbTrailLen(),
            menu_selector(ModMenuWindow::onHbLen), 30, [](int v) {
                Mod::get()->setSavedValue<int>("hb-len", std::clamp(v, 30, 480));
            });

        // how many boxes may overlap (used by Optimize)
        m_hbOvLbl = CCLabelBMFont::create("Overlap (0-20)", "chatFont.fnt");
        m_hbOvIn = this->numberRow(t, -96.f, m_hbOvLbl, hbOverlap(),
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
        g_trajLen = std::max(g_trajLen + d, 30);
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
        m_tpsIn = this->numberRow(t, 91.f, retro::text(fmt::format("Real TPS\n{}", macro::tps).c_str()), tpsctl::get(),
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
        m_mainLayer->addChildAtPosition(m_macroName, Anchor::Center, {cx, rowY(61.f)});
        m_tabs[t].nodes.push_back(m_macroName);
        auto add = [&](char const* text, SEL_MenuHandler cb, float x, float y) {
            auto btn = this->makeBtn(text, cb, 0.6f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, rowY(y)});
            m_tabs[t].nodes.push_back(btn);
        };
        add("<", menu_selector(ModMenuWindow::onMacroPrev), cx - 110.f, 61.f);
        add(">", menu_selector(ModMenuWindow::onMacroNext), cx + 110.f, 61.f);
        add(recordText(), menu_selector(ModMenuWindow::onMacroRecord), cx - 128.f, 31.f);
        add(playText(), menu_selector(ModMenuWindow::onMacroPlay), cx - 30.f, 31.f);
        add("New", menu_selector(ModMenuWindow::onMacroNew), cx + 50.f, 31.f);
        add("Delete", menu_selector(ModMenuWindow::onMacroDelete), cx + 115.f, 31.f);

        auto speedLbl = retro::text("Speedhack");
        m_mainLayer->addChildAtPosition(speedLbl, Anchor::Center, {cx - 55.f, rowY(1.f)});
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
        m_mainLayer->addChildAtPosition(speedIn, Anchor::Center, {cx + 35.f, rowY(1.f)});
        m_tabs[t].nodes.push_back(speedIn);
        auto pair = [&](char const* text, SEL_MenuHandler cb, float x) {
            auto btn = this->makeBtn(text, cb, 0.5f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, rowY(-29.f)});
            m_tabs[t].nodes.push_back(btn);
        };
        pair(stepperText(), menu_selector(ModMenuWindow::onStepper), cx - 75.f);
        pair(musicText(), menu_selector(ModMenuWindow::onMusic), cx + 75.f);
        for (int i = 0; i < 2; i++) {
            auto btn = this->makeBtn(noclipText(i).c_str(), menu_selector(ModMenuWindow::onNoclip), 0.5f);
            btn->setTag(i);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {i ? cx + 75.f : cx - 75.f, rowY(-59.f)});
            m_tabs[t].nodes.push_back(btn);
        }

        auto stepsLbl = retro::text("Steps per click");
        m_mainLayer->addChildAtPosition(stepsLbl, Anchor::Center, {cx - 55.f, rowY(-89.f)});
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
        m_mainLayer->addChildAtPosition(stepsIn, Anchor::Center, {cx + 55.f, rowY(-89.f)});
        m_tabs[t].nodes.push_back(stepsIn);

        auto holdLbl = retro::text("Hold speed /s");
        m_mainLayer->addChildAtPosition(holdLbl, Anchor::Center, {cx - 55.f, rowY(-119.f)});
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
        m_mainLayer->addChildAtPosition(holdIn, Anchor::Center, {cx + 55.f, rowY(-119.f)});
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
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, rowY(y)});
            m_tabs[t].nodes.push_back(btn);
            return btn;
        };
        for (int i = 0; i < 4; i++)
            add(basicText(i).c_str(), menu_selector(ModMenuWindow::onBasic),
                i % 2 ? right : left, 43.f - (i / 2) * 38.f)->setTag(i);
        add(permanentText(), menu_selector(ModMenuWindow::onPermanent), CX, -33.f);

        // three buttons spread along one row, measured before they are placed
        auto editSpr = retro::Button::create(editText(), true);
        auto width = [](char const* str) { return retro::Button::create(str)->getContentSize().width; };
        auto xs = rowX({width("Instant Complete"), width("Uncomplete"), width("Edit Level")}, 10.f, CX);
        add("Instant Complete", menu_selector(ModMenuWindow::onComplete), xs[0], -71.f);
        add("Uncomplete", menu_selector(ModMenuWindow::onUncomplete), xs[1], -71.f);
        auto edit = CCMenuItemSpriteExtra::create(editSpr, this, menu_selector(ModMenuWindow::onEditLevel));
        m_buttonMenu->addChildAtPosition(edit, Anchor::Center, {xs[2], rowY(-71.f)});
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
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, rowY(y)});
            m_tabs[t].nodes.push_back(btn);
            return btn;
        };
        m_botBtn = add(bot::text(), menu_selector(ModMenuWindow::onBot), left, 81.f);
        m_treeBtn = add(tree::text(), menu_selector(ModMenuWindow::onTree), right, 81.f);
        auto label = CCLabelBMFont::create("Speed (1-20)", "chatFont.fnt");
        m_speedIn = this->numberRow(t, 43.f, label, bot::speed(),
            menu_selector(ModMenuWindow::onSpeed), 1, [](int v) {
                bot::setSpeed(v);
            });
        add(bot::methodText(), menu_selector(ModMenuWindow::onMethod), left, 5.f);
        add(bot::boostText(), menu_selector(ModMenuWindow::onBoost), right, 5.f);
        add(bot::spreadText(), menu_selector(ModMenuWindow::onSpread), left, -33.f);
        add(bot::swarmText(), menu_selector(ModMenuWindow::onSwarm), right, -33.f);
        add(trackText(), menu_selector(ModMenuWindow::onTracker), left, -71.f);
        add("Drift Test", menu_selector(ModMenuWindow::onDriftTest), right, -71.f);
        add(wholeText(), menu_selector(ModMenuWindow::onWhole), left, -109.f);
        add("Copy Learned", menu_selector(ModMenuWindow::onCopyLearned), right, -109.f);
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
            bot::split(pl)) {
            Notification::create("Play a level, bot off, not a 2-player dual", NotificationIcon::Info, 2.f)->show();
            return;
        }
        auto text = driftTest(pl);
        utils::clipboard::write(text);
        FLAlertLayer::create("Drift Test", text, "OK")->show();
    }

    void onCopyLearned(CCObject*) {
        auto text = learnedText() + learned::bakeText(PlayLayer::get());
        if (!g_treeLessons.empty()) text += "\n--- tree lessons ---\n" + g_treeLessons;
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

    // ---------- open / close animation ----------
    static constexpr float SMALL = 0.05f;
    bool m_closing = false;
    CCPoint m_rest = {0.f, 0.f};

    // where the layer must sit at scale s so the top left corner stays put
    CCPoint cornerPos(float s) const {
        return {m_rest.x - W / 2 * (1.f - s), m_rest.y + H / 2 * (1.f - s)};
    }

    void zoomTo(float scale, float time, CCFiniteTimeAction* then) {
        m_mainLayer->stopAllActions();
        auto zoom = CCSpawn::createWithTwoActions(
            CCEaseOut::create(CCScaleTo::create(time, scale), 2.f),
            CCEaseOut::create(CCMoveTo::create(time, this->cornerPos(scale)), 2.f));
        if (then) m_mainLayer->runAction(CCSequence::createWithTwoActions(zoom, then));
        else m_mainLayer->runAction(zoom);
    }

public:
    void show() override {
        m_noElasticity = true;
        Popup::show();
        m_rest = m_mainLayer->getPosition();
        m_mainLayer->setScale(SMALL);
        m_mainLayer->setPosition(this->cornerPos(SMALL));
        this->zoomTo(1.f, 0.12f, nullptr);
    }

protected:
    void finishClose() { Popup::onClose(nullptr); }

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
        if (m_closing) return false;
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

        CCSize const size = {36.f, 36.f};
        this->setContentSize(size);
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({0.5f, 0.5f});
        if (auto spr = CCSprite::create("menu-orange.png"_spr)) {
            spr->setScale(size.height / spr->getContentSize().height);
            spr->setPosition({size.width / 2, size.height / 2});
            this->addChild(spr);
        }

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

// Drawn over every screen without being a child of the game's scenes,
// so game code never finds it among a scene's children
static void attachIcon() {
    if (s_icon && !s_icon->getParent()) OverlayManager::get()->addChild(s_icon, 10000);
}

static void ensureIcon(CCScene* scene) {
    if (!s_icon) {
        s_icon = FloatingIcon::create([]() { toggleMenu(); });
        if (!s_icon) return;
        s_icon->retain();
        s_icon->setID("floating-icon"_spr);

        if (Mod::get()->hasSetting("show-group-button")) {
            listenForSettingChanges<bool>("show-group-button", [](bool) {
                if (s_icon) s_icon->setVisible(iconWanted(CCDirector::get()->getRunningScene()));
            });
        }
    }
    s_icon->setVisible(iconWanted(scene));
    attachIcon();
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