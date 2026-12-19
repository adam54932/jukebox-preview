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
#include <unordered_map>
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
            if (current.size() >= 2) {
                tokens.push_back(current);
            }
            current.clear();
        }
    }
    if (current.size() >= 2) {
        tokens.push_back(current);
    }
    return tokens;
}

int scoreMatch(std::string const& haystack, std::vector<std::string> const& tokens) {
    if (haystack.empty() || tokens.empty()) return 0;
    std::string lower = toLowerCopy(haystack);
    int score = 0;
    for (auto const& tok : tokens) {
        if (lower.find(tok) != std::string::npos) {
            score += static_cast<int>(tok.size());
        }
    }
    return score;
}

std::filesystem::path resolveAudioCandidate(
    std::string const& rawRef,
    std::filesystem::path const& saveDir,
    std::unordered_map<std::string, std::filesystem::path> const& stemMap
) {
    if (rawRef.empty()) return {};
    std::error_code ec;

    std::filesystem::path candidate(rawRef);
    if (isAudioExtension(candidate)) {
        if (std::filesystem::exists(candidate, ec)) return candidate;
        if (std::filesystem::exists(saveDir / candidate, ec)) return saveDir / candidate;
        if (std::filesystem::exists(saveDir / "nongs" / candidate, ec)) return saveDir / "nongs" / candidate;
    }

    // Match by stem or filename against indexed files inside Jukebox's nongs/ folder
    std::string key = toLowerCopy(candidate.stem().string());
    if (auto it = stemMap.find(key); it != stemMap.end()) {
        return it->second;
    }
    std::string fullKey = toLowerCopy(rawRef);
    if (auto it = stemMap.find(fullKey); it != stemMap.end()) {
        return it->second;
    }
    return {};
}

void searchJsonForBestAudio(
    matjson::Value const& val,
    std::string const& parentKey,
    std::vector<std::string> const& tokens,
    std::filesystem::path const& saveDir,
    std::unordered_map<std::string, std::filesystem::path> const& stemMap,
    std::filesystem::path& bestPath,
    int& bestScore
) {
    if (val.isObject()) {
        std::string textBlob;
        std::vector<std::string> fileRefs;
        if (!parentKey.empty()) fileRefs.push_back(parentKey);

        for (auto const& [k, v] : val) {
            auto lk = toLowerCopy(k);
            if (v.isString()) {
                auto s = v.asString().unwrapOr("");
                if (lk == "name" || lk == "songname" || lk == "song_name" || lk == "title"
                    || lk == "artist" || lk == "author" || lk == "levelname" || lk == "level_name") {
                    textBlob += " " + s;
                } else if (lk == "path" || lk == "filepath" || lk == "file_path"
                    || lk == "filename" || lk == "file_name" || lk == "file"
                    || lk == "localpath" || lk == "uniqueid" || lk == "unique_id" || lk == "id") {
                    fileRefs.push_back(s);
                }
            } else if (v.isObject() && lk == "metadata") {
                for (auto const& [mk, mv] : v) {
                    if (mv.isString()) {
                        textBlob += " " + mv.asString().unwrapOr("");
                    }
                }
            }
        }

        int score = scoreMatch(textBlob, tokens);
        if (score > bestScore) {
            for (auto const& ref : fileRefs) {
                auto resolved = resolveAudioCandidate(ref, saveDir, stemMap);
                if (!resolved.empty()) {
                    bestScore = score;
                    bestPath = resolved;
                    break;
                }
            }
        }

        for (auto const& [k, v] : val) {
            searchJsonForBestAudio(v, k, tokens, saveDir, stemMap, bestPath, bestScore);
        }
    } else if (val.isArray()) {
        for (auto const& item : val) {
            searchJsonForBestAudio(item, "", tokens, saveDir, stemMap, bestPath, bestScore);
        }
    }
}

std::filesystem::path findBestMatchingAudioInJukebox(std::string const& rowTitle) {
    bool debug = Mod::get()->getSettingValue<bool>("debug-logging");
    auto jukebox = Loader::get()->getLoadedMod("fleym.nongd");
    if (!jukebox) return {};

    auto saveDirRes = jukebox->getSaveDir().toStdPath();
    if (!saveDirRes) return {};
    auto saveDir = saveDirRes.unwrap();
    auto tokens = tokenize(rowTitle);

    std::error_code ec;
    if (!std::filesystem::exists(saveDir, ec)) return {};

    // Index all audio files inside Jukebox's save folder once per lookup
    std::unordered_map<std::string, std::filesystem::path> stemMap;
    for (auto const& entry : std::filesystem::recursive_directory_iterator(saveDir, ec)) {
        if (!entry.is_regular_file(ec) || !isAudioExtension(entry.path())) continue;
        stemMap[toLowerCopy(entry.path().stem().string())] = entry.path();
        stemMap[toLowerCopy(entry.path().filename().string())] = entry.path();
    }

    if (debug) {
        log::info("[Jukebox Preview] Looking for row='{}' in '{}' ({} audio files)", rowTitle, saveDir.string(), stemMap.size());
    }

    std::filesystem::path bestPath;
    int bestScore = 0;

    // 1. Scan all JSON metadata files recursively inside Jukebox's save folder
    if (!tokens.empty()) {
        for (auto const& entry : std::filesystem::recursive_directory_iterator(saveDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (toLowerCopy(entry.path().extension().string()) != ".json") continue;

            std::ifstream ifs(entry.path());
            if (!ifs) continue;
            std::stringstream ss;
            ss << ifs.rdbuf();
            auto parsed = matjson::parse(ss.str());
            if (!parsed) continue;

            searchJsonForBestAudio(parsed.unwrap(), "", tokens, saveDir, stemMap, bestPath, bestScore);
        }
    }

    // 2. Fallback: direct filename match against indexed audio files
    if (bestPath.empty() && !tokens.empty()) {
        for (auto const& [stem, path] : stemMap) {
            int score = scoreMatch(stem, tokens);
            if (score > bestScore) {
                bestScore = score;
                bestPath = path;
            }
        }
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

    if (debug) {
        log::info("[Jukebox Preview] Best match for '{}': '{}' (score={})", rowTitle, bestPath.string(), bestScore);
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
}
