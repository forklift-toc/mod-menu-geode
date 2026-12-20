#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <cstdlib>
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

class GroupViewerPopup : public Popup {
protected:
	EditorUI* m_ui = nullptr;
	TextInput* m_input = nullptr;
	CCLabelBMFont* m_info = nullptr;

	struct Scan {
		std::vector<GameObject*> members;
		std::vector<GameObject*> triggers;
		std::map<int, int> triggerTypes;
	};

	bool init(EditorUI* ui, int startId) {
		if (!Popup::init(320.f, 220.f)) return false;
		m_ui = ui;
		this->setTitle("Group Viewer");

		m_input = TextInput::create(100.f, "Group ID");
		m_input->setCommonFilter(CommonFilter::Uint);
		m_input->setMaxCharCount(5);
		if (startId > 0) m_input->setString(std::to_string(startId));
		m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {-45.f, 60.f});

		m_info = CCLabelBMFont::create("Enter a group ID and tap View.", "chatFont.fnt");
		m_info->setScale(0.7f);
		m_mainLayer->addChildAtPosition(m_info, Anchor::Center, {0.f, 5.f});

		this->addBtn("View", {60.f, 60.f}, menu_selector(GroupViewerPopup::onView));
		this->addBtn("Select Objects", {-80.f, -45.f}, menu_selector(GroupViewerPopup::onSelectObjects));
		this->addBtn("Select Triggers", {80.f, -45.f}, menu_selector(GroupViewerPopup::onSelectTriggers));
		this->addBtn("Go To", {0.f, -85.f}, menu_selector(GroupViewerPopup::onGoTo));

		if (startId > 0) this->refresh();
		return true;
	}

	void addBtn(char const* text, CCPoint off, SEL_MenuHandler cb) {
		auto spr = ButtonSprite::create(text);
		spr->setScale(0.6f);
		auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
		m_buttonMenu->addChildAtPosition(btn, Anchor::Center, off);
	}

	int getId() {
		std::string s(m_input->getString());
		return s.empty() ? 0 : std::atoi(s.c_str());
	}

	Scan scan(int id) {
		Scan s;
		for (auto obj : CCArrayExt<GameObject*>(m_ui->m_editorLayer->m_objects)) {
			if (obj->m_groups) {
				int n = std::min<int>(obj->m_groupCount, 10);
				for (int i = 0; i < n; i++) {
					if ((*obj->m_groups)[i] == id) { s.members.push_back(obj); break; }
				}
			}
			if (auto eff = typeinfo_cast<EffectGameObject*>(obj)) {
				if (eff->m_targetGroupID == id) {
					s.triggers.push_back(obj);
					s.triggerTypes[obj->m_objectID]++;
				}
			}
		}
		return s;
	}

	void refresh() {
		int id = getId();
		if (id <= 0) { m_info->setString("Enter a group ID first."); return; }
		auto s = scan(id);
		std::string t = fmt::format(
			"Group {}\nObjects in group: {}\nTriggers targeting it: {}",
			id, s.members.size(), s.triggers.size()
		);
		if (!s.triggerTypes.empty()) {
			t += "\n";
			bool first = true;
			for (auto& [oid, count] : s.triggerTypes) {
				t += fmt::format("{}{} x{}", first ? "" : ", ", triggerName(oid), count);
				first = false;
			}
		}
		m_info->setString(t.c_str());
	}

	void selectList(std::vector<GameObject*> const& list) {
		if (list.empty()) {
			FLAlertLayer::create("Group Viewer", "Nothing to select.", "OK")->show();
			return;
		}
		auto arr = CCArray::create();
		for (auto o : list) arr->addObject(o);
		m_ui->deselectAll();
		m_ui->selectObjects(arr, true);
		this->onClose(nullptr);
	}

	void onView(CCObject*) { refresh(); }
	void onSelectObjects(CCObject*) { selectList(scan(getId()).members); }
	void onSelectTriggers(CCObject*) { selectList(scan(getId()).triggers); }

	void onGoTo(CCObject*) {
		auto s = scan(getId());
		auto& list = s.members.empty() ? s.triggers : s.members;
		if (list.empty()) {
			FLAlertLayer::create("Group Viewer", "Nothing in that group.", "OK")->show();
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
		auto layer = m_ui->m_editorLayer->m_objectLayer;
		layer->setScale(zoom);
		layer->setPosition({
			win.width / 2 - (minX + maxX) / 2 * zoom,
			win.height / 2 - (minY + maxY) / 2 * zoom
		});
		this->onClose(nullptr);
	}

public:
	static GroupViewerPopup* create(EditorUI* ui, int startId) {
		auto ret = new GroupViewerPopup;
		if (ret->init(ui, startId)) {
			ret->autorelease();
			return ret;
		}
		delete ret;
		return nullptr;
	}
};

class $modify(GroupViewerUI, EditorUI) {
	bool init(LevelEditorLayer* lel) {
		if (!EditorUI::init(lel)) return false;
		if (!Mod::get()->getSettingValue<bool>("show-group-button")) return true;

		auto spr = ButtonSprite::create("Grp");
		spr->setScale(0.6f);
		auto btn = CCMenuItemSpriteExtra::create(
			spr, this, menu_selector(GroupViewerUI::onViewGroups)
		);
		auto menu = CCMenu::create();
		menu->addChild(btn);
		menu->setID("group-viewer-menu"_spr);
		auto win = CCDirector::get()->getWinSize();
		menu->setPosition({ win.width - 30.f, win.height - 100.f });
		this->addChild(menu, 10);
		return true;
	}

	// opens the viewer; if something is selected, prefills its lowest group id
	void onViewGroups(CCObject*) {
		int startId = 0;
		if (auto sel = this->getSelectedObjects()) {
			for (auto obj : CCArrayExt<GameObject*>(sel)) {
				if (!obj->m_groups) continue;
				int n = std::min<int>(obj->m_groupCount, 10);
				for (int i = 0; i < n; i++) {
					int g = (*obj->m_groups)[i];
					if (g > 0 && (startId == 0 || g < startId)) startId = g;
				}
			}
		}
		if (auto p = GroupViewerPopup::create(this, startId)) p->show();
	}
};
