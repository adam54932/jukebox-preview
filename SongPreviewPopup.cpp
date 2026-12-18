#include "SongPreviewPopup.hpp"

#include <Geode/utils/string.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <thread>
#include <vector>

namespace {
constexpr float kPopupWidth = 340.f;
constexpr float kPopupHeight = 225.f;
constexpr float kSliderWidth = 230.f;
constexpr unsigned int kSkipStepMs = 10000;
constexpr int kMaxScanBytes = 256 * 1024; // Read in small chunks to keep RAM tiny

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

    if (m_songTitle.size() > 36) {
        m_songTitle = m_songTitle.substr(0, 33) + "...";
    }
    this->setTitle(m_songTitle.empty() ? "Song Preview" : m_songTitle);

    auto contentSize = m_mainLayer->getContentSize();
    float cx = contentSize.width / 2.f;

    // Load saved custom drop timestamp if the user pinned one previously
    if (!m_songKey.empty() && Mod::get()->hasSavedValue(savedDropKey(m_songKey))) {
        int64_t saved = Mod::get()->getSavedValue<int64_t>(savedDropKey(m_songKey), -1);
        if (saved >= 0) {
            m_dropMs = static_cast<unsigned int>(saved);
            m_hasDrop = true;
            m_isCustomDrop = true;
        }
    }

    // Status label
    m_statusLabel = CCLabelBMFont::create("Loading stream...", "chatFont.fnt");
    m_statusLabel->setScale(0.75f);
    m_statusLabel->setPosition({ cx, contentSize.height - 46.f });
    m_mainLayer->addChild(m_statusLabel);

    // Current / total time label
    m_timeLabel = CCLabelBMFont::create("00:00 / 00:00", "goldFont.fnt");
    m_timeLabel->setScale(0.55f);
    m_timeLabel->setPosition({ cx, contentSize.height - 70.f });
    m_mainLayer->addChild(m_timeLabel);

    // Seek slider
    m_seekSlider = Slider::create(
        this,
        menu_selector(SongPreviewPopup::onSliderChanged),
        0.85f
    );
    m_seekSlider->setPosition({ cx, contentSize.height - 96.f });
    m_seekSlider->setValue(0.f);
    m_seekSlider->updateBar();
    m_mainLayer->addChild(m_seekSlider);

    // Gold drop marker positioned directly over the seek slider
    m_dropMarker = CCLayerColor::create({ 255, 215, 0, 230 }, 3.f, 16.f);
    m_dropMarker->ignoreAnchorPointForPosition(false);
    m_dropMarker->setAnchorPoint({ 0.5f, 0.5f });
    m_dropMarker->setPosition({ cx, contentSize.height - 96.f });
    m_dropMarker->setVisible(false);
    m_mainLayer->addChild(m_dropMarker, 10);

    // Playback transport controls (-10s | Play/Pause | +10s)
    auto transportMenu = CCMenu::create();
    transportMenu->setPosition({ cx, contentSize.height - 134.f });
    transportMenu->setContentSize({ 240.f, 40.f });
    transportMenu->setLayout(
        RowLayout::create()
            ->setGap(16.f)
            ->setAxisAlignment(AxisAlignment::Center)
    );

    auto backSpr = ButtonSprite::create("-10s", "goldFont.fnt", "GJ_button_04.png", 0.7f);
    backSpr->setScale(0.65f);
    auto backBtn = CCMenuItemSpriteExtra::create(
        backSpr, this, menu_selector(SongPreviewPopup::onSkipBack)
    );
    transportMenu->addChild(backBtn);

    auto playSpr = CCSprite::createWithSpriteFrameName("GJ_pauseBtn_001.png");
    if (!playSpr) {
        playSpr = CCSprite::createWithSpriteFrameName("GJ_playBtn2_001.png");
    }
    playSpr->setScale(0.62f);
    m_playPauseBtn = CCMenuItemSpriteExtra::create(
        playSpr, this, menu_selector(SongPreviewPopup::onPlayPause)
    );
    transportMenu->addChild(m_playPauseBtn);

    auto fwdSpr = ButtonSprite::create("+10s", "goldFont.fnt", "GJ_button_04.png", 0.7f);
    fwdSpr->setScale(0.65f);
    auto fwdBtn = CCMenuItemSpriteExtra::create(
        fwdSpr, this, menu_selector(SongPreviewPopup::onSkipForward)
    );
    transportMenu->addChild(fwdBtn);

    transportMenu->updateLayout();
    m_mainLayer->addChild(transportMenu);

    // Drop & manual jump controls row
    auto dropMenu = CCMenu::create();
    dropMenu->setPosition({ cx, 50.f });
    dropMenu->setContentSize({ 310.f, 34.f });
    dropMenu->setLayout(
        RowLayout::create()
            ->setGap(8.f)
            ->setAxisAlignment(AxisAlignment::Center)
    );

    auto dropBtnSpr = ButtonSprite::create("Drop", "goldFont.fnt", "GJ_button_01.png", 0.7f);
    dropBtnSpr->setScale(0.62f);
    auto dropBtn = CCMenuItemSpriteExtra::create(
        dropBtnSpr, this, menu_selector(SongPreviewPopup::onJumpToDrop)
    );
    dropMenu->addChild(dropBtn);

    auto setDropSpr = ButtonSprite::create("Set Drop", "bigFont.fnt", "GJ_button_05.png", 0.65f);
    setDropSpr->setScale(0.58f);
    auto setDropBtn = CCMenuItemSpriteExtra::create(
        setDropSpr, this, menu_selector(SongPreviewPopup::onSetDrop)
    );
    dropMenu->addChild(setDropBtn);

    m_jumpInput = TextInput::create(74.f, "01:12");
    m_jumpInput->setCommonFilter(CommonFilter::Uint);
    m_jumpInput->setFilter("0123456789:");
    m_jumpInput->setMaxCharCount(7);
    m_jumpInput->setScale(0.85f);
    dropMenu->addChild(m_jumpInput);

    auto goSpr = ButtonSprite::create("Go", "bigFont.fnt", "GJ_button_02.png", 0.65f);
    goSpr->setScale(0.6f);
    auto goBtn = CCMenuItemSpriteExtra::create(
        goSpr, this, menu_selector(SongPreviewPopup::onJumpToInput)
    );
    dropMenu->addChild(goBtn);

    dropMenu->updateLayout();
    m_mainLayer->addChild(dropMenu);

    // Drop indicator caption
    m_dropLabel = CCLabelBMFont::create(
        m_hasDrop ? fmt::format("Saved drop: {}", formatMs(m_dropMs)).c_str() : "Drop: scanning...",
        "chatFont.fnt"
    );
    m_dropLabel->setScale(0.68f);
    m_dropLabel->setPosition({ cx, 20.f });
    m_mainLayer->addChild(m_dropLabel);

    // Start streaming the song file
    if (!loadAudioStream()) {
        m_statusLabel->setString("Could not open audio file.");
        m_dropLabel->setString("File missing or unsupported format");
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
        return false;
    }

    auto engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system) {
        return false;
    }

    if (Mod::get()->getSettingValue<bool>("pause-bg-music")) {
        m_savedBgVolume = engine->getBackgroundMusicVolume();
        engine->pauseBackgroundMusic();
        m_pausedBgMusic = true;
    }

    std::string utf8Path = m_audioPath.string();
    FMOD_RESULT res = engine->m_system->createSound(
        utf8Path.c_str(),
        FMOD_CREATESTREAM | FMOD_LOOP_NORMAL,
        nullptr,
        &m_sound
    );
    if (res != FMOD_OK || !m_sound) {
        m_sound = nullptr;
        return false;
    }

    m_sound->getLength(&m_lengthMs, FMOD_TIMEUNIT_MS);

    res = engine->m_system->playSound(m_sound, nullptr, false, &m_channel);
    if (res != FMOD_OK || !m_channel) {
        m_sound->release();
        m_sound = nullptr;
        m_channel = nullptr;
        return false;
    }

    float targetVol = std::clamp(m_savedBgVolume > 0.f ? m_savedBgVolume : 0.8f, 0.05f, 1.0f);
    m_channel->setVolume(targetVol);
    m_isPlaying = true;

    m_statusLabel->setString(m_audioPath.filename().string().c_str());
    updatePlayPauseSprite();
    updateTimeLabel(0);
    updateDropMarker();
    return true;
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
            engine->resumeBackgroundMusic();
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
        spr->setScale(0.62f);
        m_playPauseBtn->setNormalImage(spr);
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
    float barHalf = (kSliderWidth * 0.85f) / 2.f;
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

void SongPreviewPopup::startDropDetection() {
    auto engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system || m_lengthMs < 15000) {
        m_dropLabel->setString("Track too short for auto-drop");
        return;
    }

    WeakRef<SongPreviewPopup> self = this;
    auto cancel = m_cancelScan;
    auto pathStr = m_audioPath.string();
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
        double bytesPerSecond = static_cast<double>(sampleRate) * frameSize;

        // Bucket energy into 2-second windows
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
                // Fallback byte amplitude estimate for uncommon PCM formats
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
            (void)bytesPerSecond;
        }

        scanSound->release();
        sys->release();

        if (cancel->load() || bucketEnergy.size() < 6) return;

        // Look for the strongest upward RMS energy jump after the intro
        size_t startBucket = std::min<size_t>(std::max<size_t>(3, bucketEnergy.size() / 10), bucketEnergy.size() - 2);
        size_t bestBucket = startBucket;
        double bestScore = -1.0;

        for (size_t i = startBucket; i + 1 < bucketEnergy.size(); ++i) {
            double before = (bucketEnergy[i - 1] + bucketEnergy[i - 2] + bucketEnergy[i - 3]) / 3.0;
            double after = (bucketEnergy[i] + bucketEnergy[i + 1]) / 2.0;
            double jump = after - before;
            // Weight both jump sharpness and overall loudness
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
