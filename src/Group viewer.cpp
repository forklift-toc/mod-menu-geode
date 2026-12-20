#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <map>
#include <set>

using namespace geode::prelude;

// Select object(s), tap "Grp": shows every group on the selection,
// how many objects are in each group, and how many triggers target it.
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

	void onViewGroups(CCObject*) {
		auto selected = this->getSelectedObjects();
		if (!selected || selected->count() == 0) {
			FLAlertLayer::create("Group Viewer", "Select at least one object first.", "OK")->show();
			return;
		}

		// 1. collect group ids on the selection
		std::set<int> ids;
		for (auto obj : CCArrayExt<GameObject*>(selected)) {
			if (!obj->m_groups) continue;
			int n = std::min<int>(obj->m_groupCount, 10);
			for (int i = 0; i < n; i++) {
				int g = (*obj->m_groups)[i];
				if (g > 0) ids.insert(g);
			}
		}
		if (ids.empty()) {
			FLAlertLayer::create("Group Viewer", "The selection has no groups.", "OK")->show();
			return;
		}

		// 2. count members + targeting triggers across the whole level
		std::map<int, int> members, targeted;
		for (int id : ids) { members[id] = 0; targeted[id] = 0; }

		for (auto obj : CCArrayExt<GameObject*>(m_editorLayer->m_objects)) {
			if (obj->m_groups) {
				int n = std::min<int>(obj->m_groupCount, 10);
				for (int i = 0; i < n; i++) {
					int g = (*obj->m_groups)[i];
					auto it = members.find(g);
					if (it != members.end()) it->second++;
				}
			}
			if (auto eff = typeinfo_cast<EffectGameObject*>(obj)) {
				auto it = targeted.find(eff->m_targetGroupID);
				if (it != targeted.end()) it->second++;
			}
		}

		// 3. build the text (capped so the popup stays readable)
		std::string text;
		int shown = 0;
		for (int id : ids) {
			if (shown >= 25) {
				text += fmt::format("...and {} more groups", ids.size() - shown);
				break;
			}
			text += fmt::format(
				"Group {}: {} objects, {} targeted by triggers\n",
				id, members[id], targeted[id]
			);
			shown++;
		}

		FLAlertLayer::create(
			nullptr, "Group Viewer", text, "OK", nullptr, 340.f, true, 240.f, 1.f
		)->show();
	}
};
