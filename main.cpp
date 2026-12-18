#include "SongPreviewPopup.hpp"
#include <asp/fs/std.hpp>
#include <Geode/Geode.hpp>
#include <Geode/ui/Label.hpp>
#include <Geode/utils/string.hpp>
#include <matjson.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <typeinfo>
#include <vector>

using namespace geode::prelude;

namespace {
constexpr const char* kPreviewBtnID = "local.jukebox-preview/preview-btn";

std::string toLowerCopy(std::string s) {
    return utils::string::toLower(std::move(s));
}

bool isAudioExtension(std::filesystem::path const& p) {
    auto ext = toLowerCopy(p.extension().string());
    return ext == ".mp3" || ext == ".ogg" || ext == ".wav" || ext == ".flac";
}

bool looksLikeJukeboxPopup(CCNode* node) {
    if (!node) return false;
    std::string id = toLowerCopy(node->getID());
    std::string typeName = toLowerCopy(typeid(*node).name());
    return id.find("nong") != std::string::npos
        || id.find("jukebox") != std::string::npos
        || typeName.find("nongdropdown") != std::string::npos
        || typeName.find("nonglist") != std::string::npos
        || typeName.find("jukebox") != std::string::npos;
}

std::string collectRowText(CCNode* root) {
    if (!root) return {};
    std::string bestLabel;
    auto walk = [&](auto&& self, CCNode* n) -> void {
        if (!n) return;
        if (auto lbl = typeinfo_cast<geode::Label*>(n)) {
            std::string txt(lbl->getString());
            if (txt.size() > bestLabel.size() && txt.size() >= 3) {
                bestLabel = std::move(txt);
            }
        } else if (auto lbl = typeinfo_cast<CCLabelBMFont*>(n)) {
            std::string txt = lbl->getString() ? lbl->getString() : "";
            if (txt.size() > bestLabel.size() && txt.size() >= 3) {
                bestLabel = std::move(txt);
            }
        }
        if (auto children = n->getChildren()) {
            for (auto child : CCArrayExt<CCNode*>(children)) {
                self(self, child);
            }
        }
    };
    walk(walk, root);
    return bestLabel;
}

std::vector<std::string> tokenize(std::string const& text) {
    std::string lower = toLowerCopy(text);
    std::vector<std::string> tokens;
    std::string current;
    for (unsigned char ch : lower) {
        if (std::isalnum(ch)) {
            current.push_back(static_cast<char>(ch));
        } else if (!current.empty()) {
            if (current.size() >= 3) {
                tokens.push_back(current);
            }
            current.clear();
        }
    }
    if (current.size() >= 3) {
        tokens.push_back(current);
    }
    return tokens;
}

std::filesystem::path findFromJsonValue(
    matjson::Value const& val,
    std::vector<std::string> const& tokens,
    std::filesystem::path const& saveDir
) {
    if (val.isObject()) {
        // Check if this object describes a song whose name matches our row tokens
        std::string nameField;
        std::string fileField;
        for (auto const& [k, v] : val) {
            auto lk = toLowerCopy(k);
            if (v.isString()) {
                auto s = v.asString().unwrapOr("");
                if (lk == "name" || lk == "songname" || lk == "song_name" || lk == "title") {
                    nameField = s;
                } else if (lk == "path" || lk == "filename" || lk == "file") {
                    fileField = s;
                }
            }
        }

        if (!nameField.empty() && !fileField.empty()) {
            std::string lowerName = toLowerCopy(nameField);
            int hits = 0;
            for (auto const& tok : tokens) {
                if (lowerName.find(tok) != std::string::npos) ++hits;
            }
            if (hits > 0) {
                std::filesystem::path candidate(fileField);
                std::error_code ec;
                if (std::filesystem::exists(candidate, ec)) return candidate;
                if (std::filesystem::exists(saveDir / candidate, ec)) return saveDir / candidate;
                if (std::filesystem::exists(saveDir / "nongs" / candidate, ec)) return saveDir / "nongs" / candidate;
            }
        }

        for (auto const& [k, v] : val) {
            auto found = findFromJsonValue(v, tokens, saveDir);
            if (!found.empty()) return found;
        }
    } else if (val.isArray()) {
        for (auto const& item : val) {
            auto found = findFromJsonValue(item, tokens, saveDir);
            if (!found.empty()) return found;
        }
    }
    return {};
}

std::filesystem::path findBestMatchingAudioInJukebox(std::string const& rowTitle) {
    auto jukebox = Loader::get()->getLoadedMod("fleym.nongd");
    if (!jukebox) return {};

    auto saveDirRes = jukebox->getSaveDir().toStdPath();
    if (!saveDirRes) return {};
    auto saveDir = saveDirRes.unwrap();
    auto tokens = tokenize(rowTitle);

    std::error_code ec;

    // 1. Check Jukebox's saved JSON files (handles hashed/ID filenames)
    if (!tokens.empty() && std::filesystem::exists(saveDir, ec)) {
        for (auto const& entry : std::filesystem::directory_iterator(saveDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (toLowerCopy(entry.path().extension().string()) != ".json") continue;

            std::ifstream ifs(entry.path());
            if (!ifs) continue;
            std::stringstream ss;
            ss << ifs.rdbuf();
            auto parsed = matjson::parse(ss.str());
            if (parsed) {
                auto found = findFromJsonValue(parsed.unwrap(), tokens, saveDir);
                if (!found.empty() && isAudioExtension(found)) {
                    return found;
                }
            }
        }
    }

    // 2. Fallback: scan Jukebox's nongs/ and save folder directly by filename
    std::vector<std::filesystem::path> roots;
    roots.push_back(saveDir / "nongs");
    roots.push_back(saveDir);

    std::filesystem::path bestPath;
    int bestScore = 0;

    for (auto const& root : roots) {
        if (!std::filesystem::exists(root, ec)) continue;
        for (auto const& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
            if (!entry.is_regular_file(ec) || !isAudioExtension(entry.path())) continue;

            std::string stem = toLowerCopy(entry.path().stem().string());
            int score = 0;
            for (auto const& tok : tokens) {
                if (stem.find(tok) != std::string::npos) {
                    ++score;
                }
            }
            if (score > bestScore) {
                bestScore = score;
                bestPath = entry.path();
            }
        }
        if (!bestPath.empty()) break;
    }

    // 3. Fallback: if the row title contains a numeric GD Song ID, check GD's local songs
    if (bestPath.empty()) {
        std::string digits;
        for (unsigned char ch : rowTitle) {
            if (std::isdigit(ch)) digits.push_back(static_cast<char>(ch));
            else if (digits.size() >= 4) break;
            else digits.clear();
        }
        if (digits.size() >= 4) {
            if (auto idRes = utils::numFromString<int>(digits)) {
                std::string gdPath = MusicDownloadManager::sharedState()->pathForSong(idRes.unwrap());
                std::filesystem::path p(gdPath);
                if (!gdPath.empty() && std::filesystem::exists(p, ec)) {
                    return p;
                }
            }
        }
    }

    return bestPath;
}

bool looksLikeDownloadOrActionMenu(CCMenu* menu) {
    if (!menu || menu->getChildByID(kPreviewBtnID)) return false;
    auto children = menu->getChildren();
    if (!children || children->count() == 0) return false;

    for (auto child : CCArrayExt<CCNode*>(children)) {
        auto id = toLowerCopy(child->getID());
        if (id.find("download") != std::string::npos
            || id.find("use") != std::string::npos
            || id.find("set") != std::string::npos
            || id.find("play") != std::string::npos) {
            return true;
        }
        if (auto item = typeinfo_cast<CCMenuItemSpriteExtra*>(child)) {
            if (auto spr = item->getNormalImage()) {
                auto sprId = toLowerCopy(spr->getID());
                if (sprId.find("download") != std::string::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

class PreviewTrigger : public CCObject {
public:
    std::string songTitle;

    static PreviewTrigger* create(std::string title) {
        auto ret = new PreviewTrigger();
        ret->songTitle = std::move(title);
        ret->autorelease();
        return ret;
    }

    void onPreview(CCObject* sender) {
        std::string title = songTitle;
        if (auto btn = typeinfo_cast<CCNode*>(sender)) {
            if (auto stored = typeinfo_cast<CCString*>(btn->getUserObject("jukebox-preview/title"))) {
                title = stored->getCString();
            }
        }

        auto matchedPath = findBestMatchingAudioInJukebox(title);
        if (!matchedPath.empty()) {
            std::string key = toLowerCopy(matchedPath.filename().string());
            SongPreviewPopup::create(matchedPath, title, key)->show();
            return;
        }

        Notification::create(
            "Download this mashup in Jukebox first, then click Preview.",
            NotificationIcon::Warning
        )->show();
    }
};

void injectButtonsInPopup(CCNode* popup) {
    bool debug = Mod::get()->getSettingValue<bool>("debug-logging");
    auto walk = [&](auto&& self, CCNode* node) -> void {
        if (!node) return;
        if (auto menu = typeinfo_cast<CCMenu*>(node)) {
            if (looksLikeDownloadOrActionMenu(menu)) {
                auto rowNode = menu->getParent();
                std::string rowTitle = collectRowText(rowNode);

                auto icon = CCSprite::createWithSpriteFrameName("GJ_playMusicBtn_001.png");
                if (!icon) {
                    icon = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
                }
                icon->setScale(0.68f);

                auto trigger = PreviewTrigger::create(rowTitle);
                auto btn = CCMenuItemSpriteExtra::create(
                    icon,
                    trigger,
                    menu_selector(PreviewTrigger::onPreview)
                );
                btn->setID(kPreviewBtnID);
                btn->setUserObject("jukebox-preview/trigger", trigger);
                btn->setUserObject("jukebox-preview/title", CCString::create(rowTitle));

                menu->addChild(btn);
                menu->updateLayout();

                if (debug) {
                    log::info("[Jukebox Preview] Injected preview button next to menu '{}' (row: '{}')", menu->getID(), rowTitle);
                }
            }
        }
        if (auto children = node->getChildren()) {
            std::vector<CCNode*> list;
            list.reserve(children->count());
            for (auto child : CCArrayExt<CCNode*>(children)) {
                list.push_back(child);
            }
            for (auto child : list) {
                self(self, child);
            }
        }
    };
    walk(walk, popup);
}

class JukeboxWatcher : public CCNode {
public:
    static JukeboxWatcher* create() {
        auto ret = new JukeboxWatcher();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    void poll(float) {
        auto scene = CCDirector::sharedDirector()->getRunningScene();
        if (!scene) return;
        auto children = scene->getChildren();
        if (!children) return;

        for (auto child : CCArrayExt<CCNode*>(children)) {
            if (looksLikeJukeboxPopup(child)) {
                injectButtonsInPopup(child);
            }
        }
    }
};
} // namespace

$on_mod(Loaded) {
    auto watcher = JukeboxWatcher::create();
    watcher->retain();
    CCScheduler::get()->scheduleSelector(
        schedule_selector(JukeboxWatcher::poll),
        watcher,
        0.35f,
        false
    );
    log::info("[Jukebox Preview] Watching for Jukebox popups...");
}#include "SongPreviewPopup.hpp"
#include <asp/fs/std.hpp>
#include <Geode/Geode.hpp>
#include <Geode/ui/Label.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/string.hpp>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <typeinfo>
#include <vector>

using namespace geode::prelude;

namespace {
constexpr const char* kPreviewBtnID = "local.jukebox-preview/preview-btn";

std::string toLowerCopy(std::string s) {
    return utils::string::toLower(std::move(s));
}

bool isAudioExtension(std::filesystem::path const& p) {
    auto ext = toLowerCopy(p.extension().string());
    return ext == ".mp3" || ext == ".ogg" || ext == ".wav" || ext == ".flac";
}

bool looksLikeJukeboxPopup(CCNode* node) {
    if (!node) return false;
    std::string id = toLowerCopy(node->getID());
    std::string typeName = toLowerCopy(typeid(*node).name());
    return id.find("nong") != std::string::npos
        || id.find("jukebox") != std::string::npos
        || typeName.find("nongdropdown") != std::string::npos
        || typeName.find("nonglist") != std::string::npos
        || typeName.find("jukebox") != std::string::npos;
}

std::string collectRowText(CCNode* root) {
    if (!root) return {};
    std::string bestLabel;
    auto walk = [&](auto&& self, CCNode* n) -> void {
        if (!n) return;
        if (auto lbl = typeinfo_cast<geode::Label*>(n)) {
            std::string txt(lbl->getString());
            if (txt.size() > bestLabel.size() && txt.size() >= 3) {
                bestLabel = std::move(txt);
            }
        } else if (auto lbl = typeinfo_cast<CCLabelBMFont*>(n)) {
            std::string txt = lbl->getString() ? lbl->getString() : "";
            if (txt.size() > bestLabel.size() && txt.size() >= 3) {
                bestLabel = std::move(txt);
            }
        }
        if (auto children = n->getChildren()) {
            for (auto child : CCArrayExt<CCNode*>(children)) {
                self(self, child);
            }
        }
    };
    walk(walk, root);
    return bestLabel;
}

std::vector<std::string> tokenize(std::string const& text) {
    std::string lower = toLowerCopy(text);
    std::vector<std::string> tokens;
    std::string current;
    for (unsigned char ch : lower) {
        if (std::isalnum(ch)) {
            current.push_back(static_cast<char>(ch));
        } else if (!current.empty()) {
            if (current.size() >= 3) {
                tokens.push_back(current);
            }
            current.clear();
        }
    }
    if (current.size() >= 3) {
        tokens.push_back(current);
    }
    return tokens;
}

std::filesystem::path findBestMatchingAudioInJukebox(std::string const& rowTitle) {
    auto jukebox = Loader::get()->getLoadedMod("fleym.nongd");
    if (!jukebox) return {};

    auto saveDirRes = jukebox->getSaveDir().toStdPath();
    if (!saveDirRes) return {};
    auto saveDir = saveDirRes.unwrap();

    std::vector<std::filesystem::path> roots;
    roots.push_back(saveDir / "nongs");
    roots.push_back(saveDir);

    auto tokens = tokenize(rowTitle);
    std::filesystem::path bestPath;
    int bestScore = 0;

    std::error_code ec;
    for (auto const& root : roots) {
        if (!std::filesystem::exists(root, ec)) continue;
        for (auto const& entry : std::filesystem::recursive_directory_iterator(root, ec)) {
            if (!entry.is_regular_file(ec) || !isAudioExtension(entry.path())) continue;

            std::string stem = toLowerCopy(entry.path().stem().string());
            int score = 0;
            for (auto const& tok : tokens) {
                if (stem.find(tok) != std::string::npos) {
                    ++score;
                }
            }
            if (score > bestScore) {
                bestScore = score;
                bestPath = entry.path();
            }
        }
        if (!bestPath.empty()) break;
    }

    return bestPath;
}

bool looksLikeDownloadOrActionMenu(CCMenu* menu) {
    if (!menu || menu->getChildByID(kPreviewBtnID)) return false;
    auto children = menu->getChildren();
    if (!children || children->count() == 0) return false;

    for (auto child : CCArrayExt<CCNode*>(children)) {
        auto id = toLowerCopy(child->getID());
        if (id.find("download") != std::string::npos
            || id.find("use") != std::string::npos
            || id.find("set") != std::string::npos
            || id.find("play") != std::string::npos) {
            return true;
        }
        if (auto item = typeinfo_cast<CCMenuItemSpriteExtra*>(child)) {
            if (auto spr = item->getNormalImage()) {
                auto sprId = toLowerCopy(spr->getID());
                if (sprId.find("download") != std::string::npos) {
                    return true;
                }
            }
        }
    }
    return false;
}

class PreviewTrigger : public CCObject {
public:
    std::string songTitle;

    static PreviewTrigger* create(std::string title) {
        auto ret = new PreviewTrigger();
        ret->songTitle = std::move(title);
        ret->autorelease();
        return ret;
    }

    void onPreview(CCObject* sender) {
        std::string title = songTitle;
        if (auto btn = typeinfo_cast<CCNode*>(sender)) {
            if (auto stored = typeinfo_cast<CCString*>(btn->getUserObject("jukebox-preview/title"))) {
                title = stored->getCString();
            }
        }

        auto matchedPath = findBestMatchingAudioInJukebox(title);
        if (!matchedPath.empty()) {
            std::string key = toLowerCopy(matchedPath.filename().string());
            SongPreviewPopup::create(matchedPath, title, key)->show();
            return;
        }

        geode::createQuickPopup(
            "Preview Song",
            fmt::format(
                "Could not find a local downloaded file matching <cy>{}</c> in Jukebox's folder.\n\n"
                "Download it first in Jukebox, or pick a local MP3/OGG file now?",
                title.empty() ? "this track" : title
            ),
            "Cancel",
            "Pick File",
            [title](FLAlertLayer*, bool pickFile) {
                if (!pickFile) return;
                file::FilePickOptions opts;
                opts.filters.push_back({
                    "Audio Files",
                    { "*.mp3", "*.ogg", "*.wav", "*.flac" }
                });
                async::spawn(
                    file::pick(file::PickMode::OpenFile, opts),
                    [title](Result<std::optional<asp::fs::Path>> res) {
                        if (!res || !res.unwrap().has_value()) return;
                        auto chosenRes = res.unwrap().value().toStdPath();
                        if (!chosenRes) return;
                        auto chosen = chosenRes.unwrap();
                        std::string key = toLowerCopy(chosen.filename().string());
                        SongPreviewPopup::create(chosen, title, key)->show();
                    }
                );
            }
        );
    }
};

void injectButtonsInPopup(CCNode* popup) {
    bool debug = Mod::get()->getSettingValue<bool>("debug-logging");
    auto walk = [&](auto&& self, CCNode* node) -> void {
        if (!node) return;
        if (auto menu = typeinfo_cast<CCMenu*>(node)) {
            if (looksLikeDownloadOrActionMenu(menu)) {
                auto rowNode = menu->getParent();
                std::string rowTitle = collectRowText(rowNode);

                auto icon = CCSprite::createWithSpriteFrameName("GJ_playMusicBtn_001.png");
                if (!icon) {
                    icon = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
                }
                icon->setScale(0.68f);

                auto trigger = PreviewTrigger::create(rowTitle);
                auto btn = CCMenuItemSpriteExtra::create(
                    icon,
                    trigger,
                    menu_selector(PreviewTrigger::onPreview)
                );
                btn->setID(kPreviewBtnID);
                btn->setUserObject("jukebox-preview/trigger", trigger);
                btn->setUserObject("jukebox-preview/title", CCString::create(rowTitle));

                menu->addChild(btn);
                menu->updateLayout();

                if (debug) {
                    log::info("[Jukebox Preview] Injected preview button next to menu '{}' (row: '{}')", menu->getID(), rowTitle);
                }
            }
        }
        if (auto children = node->getChildren()) {
            std::vector<CCNode*> list;
            list.reserve(children->count());
            for (auto child : CCArrayExt<CCNode*>(children)) {
                list.push_back(child);
            }
            for (auto child : list) {
                self(self, child);
            }
        }
    };
    walk(walk, popup);
}

class JukeboxWatcher : public CCNode {
public:
    static JukeboxWatcher* create() {
        auto ret = new JukeboxWatcher();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }

    void poll(float) {
        auto scene = CCDirector::sharedDirector()->getRunningScene();
        if (!scene) return;
        auto children = scene->getChildren();
        if (!children) return;

        for (auto child : CCArrayExt<CCNode*>(children)) {
            if (looksLikeJukeboxPopup(child)) {
                injectButtonsInPopup(child);
            }
        }
    }
};
} // namespace

$on_mod(Loaded) {
    auto watcher = JukeboxWatcher::create();
    watcher->retain();
    CCScheduler::get()->scheduleSelector(
        schedule_selector(JukeboxWatcher::poll),
        watcher,
        0.35f,
        false
    );
    log::info("[Jukebox Preview] Watching for Jukebox popups...");
}
