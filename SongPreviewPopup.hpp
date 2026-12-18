#pragma once

#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>

using namespace geode::prelude;

class SongPreviewPopup : public Popup {
protected:
    std::filesystem::path m_audioPath;
    std::string m_songTitle;
    std::string m_songKey;

    FMOD::Sound* m_sound = nullptr;
    FMOD::Channel* m_channel = nullptr;
    unsigned int m_lengthMs = 0;
    unsigned int m_dropMs = 0;
    bool m_hasDrop = false;
    bool m_isCustomDrop = false;
    bool m_isPlaying = false;
    bool m_isScrubbing = false;
    bool m_pausedBgMusic = false;
    bool m_isMuted = false;
    float m_savedBgVolume = 1.0f;
    float m_volume = 0.8f;

    std::shared_ptr<std::atomic<bool>> m_cancelScan;

    CCLabelBMFont* m_timeLabel = nullptr;
    CCLabelBMFont* m_dropLabel = nullptr;
    CCLabelBMFont* m_statusLabel = nullptr;
    CCLabelBMFont* m_volumeLabel = nullptr;
    Slider* m_seekSlider = nullptr;
    Slider* m_volumeSlider = nullptr;
    CCLayerColor* m_dropMarker = nullptr;
    CCMenuItemSpriteExtra* m_playPauseBtn = nullptr;
    CCMenuItemSpriteExtra* m_muteBtn = nullptr;
    TextInput* m_jumpInput = nullptr;

    bool init(std::filesystem::path audioPath, std::string songTitle, std::string songKey);
    void onClose(CCObject* sender) override;
    void update(float dt) override;

    bool loadAudioStream();
    void stopAndReleaseAudio();
    void updatePlayPauseSprite();
    void applyVolume();
    void updateTimeLabel(unsigned int currentMs);
    void updateDropMarker();
    void seekToMs(unsigned int targetMs);
    void startDropDetection();

    void onPlayPause(CCObject* sender);
    void onSkipBack(CCObject* sender);
    void onSkipForward(CCObject* sender);
    void onJumpToDrop(CCObject* sender);
    void onSetDrop(CCObject* sender);
    void onJumpToInput(CCObject* sender);
    void onSliderChanged(CCObject* sender);
    void onVolumeChanged(CCObject* sender);
    void onToggleMute(CCObject* sender);

    static std::string formatMs(unsigned int ms);
    static std::optional<unsigned int> parseTimestamp(std::string const& input);

public:
    static SongPreviewPopup* create(
        std::filesystem::path audioPath,
        std::string songTitle,
        std::string songKey
    );

    ~SongPreviewPopup() override;
};
