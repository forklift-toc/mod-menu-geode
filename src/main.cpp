#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/modify/EditorUI.hpp>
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

// ---------------------------------------------------------------
// The mod menu window: tabs on the left, content on the right.
// Drag it by the title bar. It does NOT block the editor behind it.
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
	CCLabelBMFont* m_info = nullptr;
	std::vector<Tab> m_tabs;
	bool m_dragging = false;
	CCPoint m_last = {0.f, 0.f};

	bool init(EditorUI* ui) {
		if (!Popup::init(W, H)) return false;
		m_ui = ui;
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
