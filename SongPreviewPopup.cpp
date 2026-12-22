#include "SongPreviewPopup.hpp"

#include <Geode/utils/string.hpp>
#include <fmod_errors.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <thread>
#include <vector>

namespace {
constexpr float kPopupWidth = 370.f;
constexpr float kPopupHeight = 250.f;
constexpr float kSeekSliderScale = 1.0f;
constexpr float kSeekBaseWidth = 200.f;
constexpr unsigned int kSkipStepMs = 10000;
constexpr int kMaxScanBytes = 256 * 1024;

std::string pathToUtf8(std::filesystem::path const& path) {
    auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string savedDropKey(std::string const& songKey) {
    return "drop-ms-" + songKey;
}
} // namespace

SongPreviewPopup* SongPreviewPopup::create(
    std::filesystem::path audioPath,
    std::string songTitle,
    std::string songKey
) {
    auto ret = new SongPreviewPopup();
    if (ret->init(std::move(audioPath), std::move(songTitle), std::move(songKey))) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

SongPreviewPopup::~SongPreviewPopup() {
    if (m_cancelScan) {
        m_cancelScan->store(true);
    }
    stopAndReleaseAudio();
}

bool SongPreviewPopup::init(
    std::filesystem::path audioPath,
    std::string songTitle,
    std::string songKey
) {
    if (!Popup::init(kPopupWidth, kPopupHeight)) {
        return false;
    }

    m_audioPath = std::move(audioPath);
    m_songTitle = std::move(songTitle);
    m_songKey = std::move(songKey);
    m_cancelScan = std::make_shared<std::atomic<bool>>(false);
    m_volume = std::clamp(Mod::get()->getSavedValue<float>("preview-volume", 0.8f), 0.f, 1.f);

    if (m_songTitle.size() > 40) {
        m_songTitle = m_songTitle.substr(0, 37) + "...";
    }
    this->setTitle(m_songTitle.empty() ? "Song Preview" : m_songTitle);
    if (m_title) {
        m_title->setLimitLabelWidth(320.f, 0.68f, 0.32f);
    }

    auto contentSize = m_mainLayer->getContentSize();
    float cx = contentSize.width / 2.f;

    if (!m_songKey.empty() && Mod::get()->hasSavedValue(savedDropKey(m_songKey))) {
        int64_t saved = Mod::get()->getSavedValue<int64_t>(savedDropKey(m_songKey), -1);
        if (saved >= 0) {
            m_dropMs = static_cast<unsigned int>(saved);
            m_hasDrop = true;
            m_isCustomDrop = true;
        }
    }

    // Status line
    m_statusLabel = CCLabelBMFont::create("Loading stream...", "chatFont.fnt");
    m_statusLabel->setScale(0.72f);
    m_statusLabel->setPosition({ cx, contentSize.height - 44.f });
    m_mainLayer->addChild(m_statusLabel);

    // Current / total time display
    m_timeLabel = CCLabelBMFont::create("00:00 / 00:00", "goldFont.fnt");
    m_timeLabel->setScale(0.58f);
    m_timeLabel->setPosition({ cx, contentSize.height - 68.f });
    m_mainLayer->addChild(m_timeLabel);

    // Seek bar
    m_seekSlider = Slider::create(
        this,
        menu_selector(SongPreviewPopup::onSliderChanged),
        kSeekSliderScale
    );
    m_seekSlider->setPosition({ cx, contentSize.height - 92.f });
    m_seekSlider->setValue(0.f);
    m_seekSlider->updateBar();
    m_mainLayer->addChild(m_seekSlider);

    // Gold drop marker tick on the seek bar
    m_dropMarker = CCLayerColor::create({ 255, 215, 0, 235 }, 3.f, 16.f);
    m_dropMarker->ignoreAnchorPointForPosition(false);
    m_dropMarker->setAnchorPoint({ 0.5f, 0.5f });
    m_dropMarker->setPosition({ cx, contentSize.height - 92.f });
    m_dropMarker->setVisible(false);
    m_mainLayer->addChild(m_dropMarker, 10);

    // Transport controls (-10s | Play/Pause | +10s)
    auto transportMenu = CCMenu::create();
    transportMenu->setPosition({ cx, contentSize.height - 130.f });
    transportMenu->setContentSize({ 240.f, 40.f });
    transportMenu->setLayout(
        RowLayout::create()
            ->setGap(16.f)
            ->setAxisAlignment(AxisAlignment::Center)
    );

    auto backSpr = ButtonSprite::create("-10s", "goldFont.fnt", "GJ_button_04.png", 0.7f);
    backSpr->setScale(0.65f);
    transportMenu->addChild(CCMenuItemSpriteExtra::create(
        backSpr, this, menu_selector(SongPreviewPopup::onSkipBack)
    ));

    auto playSpr = CCSprite::createWithSpriteFrameName("GJ_pauseBtn_001.png");
    if (!playSpr) {
        playSpr = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
    }
    if (playSpr) {
        constexpr float kPlayPauseTargetSize = 36.f;
        auto sz = playSpr->getContentSize();
        float maxDim = std::max(sz.width, sz.height);
        if (maxDim > 0.f) {
            playSpr->setScale(kPlayPauseTargetSize / maxDim);
        }
        m_playPauseBtn = CCMenuItemSpriteExtra::create(
            playSpr, this, menu_selector(SongPreviewPopup::onPlayPause)
        );
        m_playPauseBtn->setContentSize({ kPlayPauseTargetSize, kPlayPauseTargetSize });
        transportMenu->addChild(m_playPauseBtn);
    }

    auto fwdSpr = ButtonSprite::create("+10s", "goldFont.fnt", "GJ_button_04.png", 0.7f);
    fwdSpr->setScale(0.65f);
    transportMenu->addChild(CCMenuItemSpriteExtra::create(
        fwdSpr, this, menu_selector(SongPreviewPopup::onSkipForward)
    ));

    transportMenu->updateLayout();
    m_mainLayer->addChild(transportMenu);

    // Volume row (Mute button | Volume Slider | Percentage label)
    auto volMenu = CCMenu::create();
    volMenu->setPosition({ cx - 102.f, contentSize.height - 166.f });
    volMenu->setContentSize({ 50.f, 28.f });
    auto muteSpr = ButtonSprite::create("Vol", "goldFont.fnt", "GJ_button_04.png", 0.65f);
    muteSpr->setScale(0.52f);
    m_muteBtn = CCMenuItemSpriteExtra::create(
        muteSpr, this, menu_selector(SongPreviewPopup::onToggleMute)
    );
    volMenu->addChild(m_muteBtn);
    m_mainLayer->addChild(volMenu);

    m_volumeSlider = Slider::create(
        this,
        menu_selector(SongPreviewPopup::onVolumeChanged),
        0.72f
    );
    m_volumeSlider->setPosition({ cx, contentSize.height - 166.f });
    m_volumeSlider->setValue(m_volume);
    m_volumeSlider->updateBar();
    m_mainLayer->addChild(m_volumeSlider);

    m_volumeLabel = CCLabelBMFont::create(
        fmt::format("{}%", static_cast<int>(std::round(m_volume * 100.f))).c_str(),
        "bigFont.fnt"
    );
    m_volumeLabel->setScale(0.38f);
    m_volumeLabel->setPosition({ cx + 106.f, contentSize.height - 166.f });
    m_mainLayer->addChild(m_volumeLabel);

    // Drop & manual timestamp jump row
    auto dropMenu = CCMenu::create();
    dropMenu->setPosition({ cx, 48.f });
    dropMenu->setContentSize({ 330.f, 34.f });
    dropMenu->setLayout(
        RowLayout::create()
            ->setGap(8.f)
            ->setAxisAlignment(AxisAlignment::Center)
    );

    auto dropBtnSpr = ButtonSprite::create("Drop", "goldFont.fnt", "GJ_button_01.png", 0.7f);
    dropBtnSpr->setScale(0.62f);
    dropMenu->addChild(CCMenuItemSpriteExtra::create(
        dropBtnSpr, this, menu_selector(SongPreviewPopup::onJumpToDrop)
    ));

    auto setDropSpr = ButtonSprite::create("Set Drop", "bigFont.fnt", "GJ_button_05.png", 0.65f);
    setDropSpr->setScale(0.58f);
    dropMenu->addChild(CCMenuItemSpriteExtra::create(
        setDropSpr, this, menu_selector(SongPreviewPopup::onSetDrop)
    ));

    m_jumpInput = TextInput::create(76.f, "01:12");
    m_jumpInput->setFilter("0123456789:");
    m_jumpInput->setMaxCharCount(7);
    m_jumpInput->setScale(0.85f);
    dropMenu->addChild(m_jumpInput);

    auto goSpr = ButtonSprite::create("Go", "bigFont.fnt", "GJ_button_02.png", 0.65f);
    goSpr->setScale(0.6f);
    dropMenu->addChild(CCMenuItemSpriteExtra::create(
        goSpr, this, menu_selector(SongPreviewPopup::onJumpToInput)
    ));

    dropMenu->updateLayout();
    m_mainLayer->addChild(dropMenu);

    m_dropLabel = CCLabelBMFont::create(
        m_hasDrop ? fmt::format("Saved drop: {}", formatMs(m_dropMs)).c_str() : "Drop: scanning...",
        "chatFont.fnt"
    );
    m_dropLabel->setScale(0.66f);
    m_dropLabel->setPosition({ cx, 18.f });
    m_mainLayer->addChild(m_dropLabel);

    if (!loadAudioStream()) {
        return true;
    }

    if (Mod::get()->getSettingValue<bool>("auto-detect-drop") && !m_isCustomDrop) {
        startDropDetection();
    } else if (!m_hasDrop) {
        m_dropLabel->setString("No drop set (use Set Drop)");
    } else {
        updateDropMarker();
    }

    this->scheduleUpdate();
    return true;
}

bool SongPreviewPopup::loadAudioStream() {
    std::error_code ec;
    if (m_audioPath.empty() || !std::filesystem::exists(m_audioPath, ec)) {
        m_statusLabel->setString(fmt::format("Missing: {}", m_audioPath.filename().string()).c_str());
        m_dropLabel->setString("File not found on disk");
        return false;
    }

    auto engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system) {
        m_statusLabel->setString("FMOD audio engine unavailable.");
        m_dropLabel->setString("Try restarting Geometry Dash");
        return false;
    }

    std::string utf8Path = pathToUtf8(m_audioPath);
    FMOD_RESULT res = engine->m_system->createSound(
        utf8Path.c_str(),
        FMOD_CREATESTREAM | FMOD_LOOP_NORMAL,
        nullptr,
        &m_sound
    );
    if (res != FMOD_OK || !m_sound) {
        // Fallback: try non-streaming FMOD_DEFAULT in case codec rejects streaming
        res = engine->m_system->createSound(
            utf8Path.c_str(),
            FMOD_DEFAULT | FMOD_LOOP_NORMAL,
            nullptr,
            &m_sound
        );
    }
    if (res != FMOD_OK || !m_sound) {
        m_sound = nullptr;
        m_statusLabel->setString(
            fmt::format("FMOD err {}: {}", static_cast<int>(res), m_audioPath.filename().string()).c_str()
        );
        m_dropLabel->setString(FMOD_ErrorString(res));
        return false;
    }

    m_sound->getLength(&m_lengthMs, FMOD_TIMEUNIT_MS);

    res = engine->m_system->playSound(m_sound, nullptr, false, &m_channel);
    if (res != FMOD_OK || !m_channel) {
        m_sound->release();
        m_sound = nullptr;
        m_channel = nullptr;
        m_statusLabel->setString(
            fmt::format("Play err {}: {}", static_cast<int>(res), m_audioPath.filename().string()).c_str()
        );
        m_dropLabel->setString(FMOD_ErrorString(res));
        return false;
    }

    if (Mod::get()->getSettingValue<bool>("pause-bg-music")) {
        m_savedBgVolume = engine->getBackgroundMusicVolume();
        engine->pauseAllMusic(true);
        m_pausedBgMusic = true;
    }

    m_isPlaying = true;
    applyVolume();

    m_statusLabel->setString(m_audioPath.filename().string().c_str());
    updatePlayPauseSprite();
    updateTimeLabel(0);
    updateDropMarker();
    return true;
}

void SongPreviewPopup::applyVolume() {
    float effective = m_isMuted ? 0.f : m_volume;
    if (m_channel) {
        m_channel->setVolume(effective);
    }
    if (m_volumeLabel) {
        if (m_isMuted) {
            m_volumeLabel->setString("Mute");
        } else {
            m_volumeLabel->setString(
                fmt::format("{}%", static_cast<int>(std::round(m_volume * 100.f))).c_str()
            );
        }
    }
}

void SongPreviewPopup::stopAndReleaseAudio() {
    if (m_channel) {
        m_channel->stop();
        m_channel = nullptr;
    }
    if (m_sound) {
        m_sound->release();
        m_sound = nullptr;
    }
    m_isPlaying = false;

    if (m_pausedBgMusic) {
        if (auto engine = FMODAudioEngine::sharedEngine()) {
            engine->resumeAllMusic();
        }
        m_pausedBgMusic = false;
    }
}

void SongPreviewPopup::onClose(CCObject* sender) {
    if (m_cancelScan) {
        m_cancelScan->store(true);
    }
    this->unscheduleUpdate();
    stopAndReleaseAudio();
    Popup::onClose(sender);
}

void SongPreviewPopup::update(float) {
    if (!m_channel || m_lengthMs == 0 || m_isScrubbing) {
        return;
    }

    unsigned int posMs = 0;
    if (m_channel->getPosition(&posMs, FMOD_TIMEUNIT_MS) == FMOD_OK) {
        float ratio = std::clamp(static_cast<float>(posMs) / static_cast<float>(m_lengthMs), 0.f, 1.f);
        if (m_seekSlider) {
            m_seekSlider->setValue(ratio);
            m_seekSlider->updateBar();
        }
        updateTimeLabel(posMs);
    }
}

void SongPreviewPopup::updatePlayPauseSprite() {
    if (!m_playPauseBtn) return;
    auto frameName = m_isPlaying ? "GJ_pauseBtn_001.png" : "GJ_playBtn2_001.png";
    if (auto spr = CCSprite::createWithSpriteFrameName(frameName)) {
        constexpr float kPlayPauseTargetSize = 36.f;
        auto sz = spr->getContentSize();
        float maxDim = std::max(sz.width, sz.height);
        if (maxDim > 0.f) {
            spr->setScale(kPlayPauseTargetSize / maxDim);
        }
        m_playPauseBtn->setNormalImage(spr);
        m_playPauseBtn->updateSprite();
        m_playPauseBtn->setContentSize({ kPlayPauseTargetSize, kPlayPauseTargetSize });
    }
}

void SongPreviewPopup::updateTimeLabel(unsigned int currentMs) {
    if (!m_timeLabel) return;
    m_timeLabel->setString(fmt::format("{} / {}", formatMs(currentMs), formatMs(m_lengthMs)).c_str());
}

void SongPreviewPopup::updateDropMarker() {
    if (!m_dropMarker || !m_seekSlider || !m_hasDrop || m_lengthMs == 0) {
        if (m_dropMarker) m_dropMarker->setVisible(false);
        return;
    }
    float ratio = std::clamp(static_cast<float>(m_dropMs) / static_cast<float>(m_lengthMs), 0.f, 1.f);
    float sliderX = m_seekSlider->getPositionX();
    float barHalf = (kSeekBaseWidth * kSeekSliderScale) / 2.f;
    m_dropMarker->setPositionX(sliderX - barHalf + ratio * (barHalf * 2.f));
    m_dropMarker->setVisible(true);
}

void SongPreviewPopup::seekToMs(unsigned int targetMs) {
    if (!m_channel || m_lengthMs == 0) return;
    unsigned int clamped = std::min(targetMs, m_lengthMs > 500 ? m_lengthMs - 500 : m_lengthMs);
    m_channel->setPosition(clamped, FMOD_TIMEUNIT_MS);
    float ratio = std::clamp(static_cast<float>(clamped) / static_cast<float>(m_lengthMs), 0.f, 1.f);
    if (m_seekSlider) {
        m_seekSlider->setValue(ratio);
        m_seekSlider->updateBar();
    }
    updateTimeLabel(clamped);
}

void SongPreviewPopup::onPlayPause(CCObject*) {
    if (!m_channel) return;
    m_isPlaying = !m_isPlaying;
    m_channel->setPaused(!m_isPlaying);
    updatePlayPauseSprite();
}

void SongPreviewPopup::onSkipBack(CCObject*) {
    if (!m_channel) return;
    unsigned int posMs = 0;
    m_channel->getPosition(&posMs, FMOD_TIMEUNIT_MS);
    seekToMs(posMs > kSkipStepMs ? posMs - kSkipStepMs : 0);
}

void SongPreviewPopup::onSkipForward(CCObject*) {
    if (!m_channel) return;
    unsigned int posMs = 0;
    m_channel->getPosition(&posMs, FMOD_TIMEUNIT_MS);
    seekToMs(posMs + kSkipStepMs);
}

void SongPreviewPopup::onJumpToDrop(CCObject*) {
    if (!m_hasDrop) {
        Notification::create("No drop detected yet — use Set Drop!", NotificationIcon::Info)->show();
        return;
    }
    seekToMs(m_dropMs);
    if (!m_isPlaying && m_channel) {
        m_isPlaying = true;
        m_channel->setPaused(false);
        updatePlayPauseSprite();
    }
}

void SongPreviewPopup::onSetDrop(CCObject*) {
    if (!m_channel) return;
    unsigned int posMs = 0;
    if (m_channel->getPosition(&posMs, FMOD_TIMEUNIT_MS) != FMOD_OK) return;

    m_dropMs = posMs;
    m_hasDrop = true;
    m_isCustomDrop = true;

    if (!m_songKey.empty()) {
        Mod::get()->setSavedValue<int64_t>(savedDropKey(m_songKey), static_cast<int64_t>(posMs));
    }

    m_dropLabel->setString(fmt::format("Saved drop: {}", formatMs(m_dropMs)).c_str());
    updateDropMarker();
    Notification::create(fmt::format("Drop saved at {}", formatMs(posMs)), NotificationIcon::Success)->show();
}

void SongPreviewPopup::onJumpToInput(CCObject*) {
    if (!m_jumpInput) return;
    auto parsed = parseTimestamp(m_jumpInput->getString());
    if (!parsed.has_value()) {
        Notification::create("Use MM:SS or seconds (e.g. 01:12 or 72)", NotificationIcon::Warning)->show();
        return;
    }
    seekToMs(parsed.value());
}

void SongPreviewPopup::onSliderChanged(CCObject*) {
    if (!m_channel || !m_seekSlider || m_lengthMs == 0) return;
    m_isScrubbing = true;
    float value = std::clamp(m_seekSlider->getValue(), 0.f, 1.f);
    unsigned int targetMs = static_cast<unsigned int>(value * static_cast<float>(m_lengthMs));
    seekToMs(targetMs);
    m_isScrubbing = false;
}

void SongPreviewPopup::onVolumeChanged(CCObject*) {
    if (!m_volumeSlider) return;
    m_volume = std::clamp(m_volumeSlider->getValue(), 0.f, 1.f);
    m_isMuted = (m_volume <= 0.001f);
    Mod::get()->setSavedValue<float>("preview-volume", m_volume);
    applyVolume();
}

void SongPreviewPopup::onToggleMute(CCObject*) {
    m_isMuted = !m_isMuted;
    applyVolume();
}

void SongPreviewPopup::startDropDetection() {
    auto engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system || m_lengthMs < 15000) {
        m_dropLabel->setString("Track too short for auto-drop");
        return;
    }

    WeakRef<SongPreviewPopup> self = this;
    auto cancel = m_cancelScan;
    auto pathStr = pathToUtf8(m_audioPath);
    auto totalMs = m_lengthMs;

    std::thread([self, cancel, pathStr, totalMs]() {
        FMOD::System* sys = nullptr;
        if (FMOD::System_Create(&sys) != FMOD_OK || !sys) return;
        sys->setOutput(FMOD_OUTPUTTYPE_NOSOUND);
        if (sys->init(1, FMOD_INIT_NORMAL, nullptr) != FMOD_OK) {
            sys->release();
            return;
        }

        FMOD::Sound* scanSound = nullptr;
        if (sys->createSound(pathStr.c_str(), FMOD_OPENONLY | FMOD_CREATESTREAM, nullptr, &scanSound) != FMOD_OK || !scanSound) {
            sys->release();
            return;
        }

        FMOD_SOUND_FORMAT format = FMOD_SOUND_FORMAT_NONE;
        int channels = 0, bits = 0;
        scanSound->getFormat(nullptr, &format, &channels, &bits);
        float sampleRate = 44100.f;
        int priority = 0;
        scanSound->getDefaults(&sampleRate, &priority);

        unsigned int lengthBytes = 0;
        scanSound->getLength(&lengthBytes, FMOD_TIMEUNIT_PCMBYTES);

        if (channels <= 0 || bits <= 0 || lengthBytes == 0 || sampleRate <= 0.f) {
            scanSound->release();
            sys->release();
            return;
        }

        int bytesPerSample = bits / 8;
        int frameSize = bytesPerSample * channels;
        if (bytesPerSample <= 0 || frameSize <= 0) {
            scanSound->release();
            sys->release();
            return;
        }

        std::vector<double> bucketEnergy;
        std::vector<uint8_t> buf(kMaxScanBytes);
        double accum = 0.0;
        size_t accumSamples = 0;
        size_t samplesPerBucket = static_cast<size_t>(sampleRate * 2.0);

        while (!cancel->load()) {
            unsigned int readBytes = 0;
            FMOD_RESULT r = scanSound->readData(buf.data(), static_cast<unsigned int>(buf.size()), &readBytes);
            if (readBytes == 0 || (r != FMOD_OK && r != FMOD_ERR_FILE_EOF)) {
                break;
            }

            if (format == FMOD_SOUND_FORMAT_PCM16 && frameSize >= 2) {
                for (unsigned int i = 0; i + 1 < readBytes; i += frameSize) {
                    int16_t s = static_cast<int16_t>(buf[i] | (buf[i + 1] << 8));
                    double norm = static_cast<double>(s) / 32768.0;
                    accum += norm * norm;
                    if (++accumSamples >= samplesPerBucket) {
                        bucketEnergy.push_back(std::sqrt(accum / static_cast<double>(accumSamples)));
                        accum = 0.0;
                        accumSamples = 0;
                    }
                }
            } else {
                for (unsigned int i = 0; i < readBytes; i += frameSize) {
                    double norm = (static_cast<double>(buf[i]) - 128.0) / 128.0;
                    accum += norm * norm;
                    if (++accumSamples >= samplesPerBucket) {
                        bucketEnergy.push_back(std::sqrt(accum / static_cast<double>(accumSamples)));
                        accum = 0.0;
                        accumSamples = 0;
                    }
                }
            }

            if (r == FMOD_ERR_FILE_EOF) break;
        }

        scanSound->release();
        sys->release();

        if (cancel->load() || bucketEnergy.size() < 6) return;

        size_t startBucket = std::min<size_t>(std::max<size_t>(3, bucketEnergy.size() / 10), bucketEnergy.size() - 2);
        size_t bestBucket = startBucket;
        double bestScore = -1.0;

        for (size_t i = startBucket; i + 1 < bucketEnergy.size(); ++i) {
            double before = (bucketEnergy[i - 1] + bucketEnergy[i - 2] + bucketEnergy[i - 3]) / 3.0;
            double after = (bucketEnergy[i] + bucketEnergy[i + 1]) / 2.0;
            double jump = after - before;
            double score = jump * 1.6 + after * 0.4;
            if (score > bestScore) {
                bestScore = score;
                bestBucket = i;
            }
        }

        unsigned int detectedMs = static_cast<unsigned int>(bestBucket * 2000);
        if (detectedMs >= totalMs) {
            detectedMs = totalMs / 3;
        }

        Loader::get()->queueInMainThread([self, cancel, detectedMs]() {
            if (cancel->load()) return;
            auto locked = self.lock();
            if (!locked || locked->m_isCustomDrop) return;
            locked->m_dropMs = detectedMs;
            locked->m_hasDrop = true;
            if (locked->m_dropLabel) {
                locked->m_dropLabel->setString(
                    fmt::format("Auto drop: {} (Set Drop to adjust)", formatMs(detectedMs)).c_str()
                );
            }
            locked->updateDropMarker();
        });
    }).detach();
}

std::string SongPreviewPopup::formatMs(unsigned int ms) {
    unsigned int totalSec = ms / 1000;
    unsigned int mins = totalSec / 60;
    unsigned int secs = totalSec % 60;
    return fmt::format("{:02}:{:02}", mins, secs);
}

std::optional<unsigned int> SongPreviewPopup::parseTimestamp(std::string const& input) {
    auto trimmed = utils::string::trim(input);
    if (trimmed.empty()) return std::nullopt;

    auto colon = trimmed.find(':');
    if (colon != std::string::npos) {
        auto minStr = trimmed.substr(0, colon);
        auto secStr = trimmed.substr(colon + 1);
        auto mins = utils::numFromString<unsigned int>(minStr);
        auto secs = utils::numFromString<unsigned int>(secStr);
        if (!mins || !secs || secs.unwrap() >= 60) return std::nullopt;
        return (mins.unwrap() * 60 + secs.unwrap()) * 1000;
    }

    auto secs = utils::numFromString<unsigned int>(trimmed);
    if (!secs) return std::nullopt;
    return secs.unwrap() * 1000;
}
