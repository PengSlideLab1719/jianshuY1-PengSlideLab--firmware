#pragma once

#include <Arduino.h>
#include <Preferences.h>

enum class Setting : uint8_t {
    Size, Line, Paragraph, Margin, Indent, Alignment, Orientation, Invert, Weight,
    Progress, Hints, FrontFlip, SideFlip, FontScope, Picture, SystemPicture,
    Sleep, Lock, BleWindow, Remote, ImmersiveLock, Microphone, MicChannel, HomeSpace, FullRefresh,
    Sunlight, Count
};

struct SettingSpec {
    Setting key;
    const char* id;
    const char* group;
    const char* label;
    const char* options[6];
    uint8_t count;
    uint8_t initial;
};

extern const SettingSpec settingsSpec[static_cast<unsigned>(Setting::Count)];
extern const size_t settingsCount;
extern const char* const settingsGroups[];
extern const size_t settingsGroupCount;

String jsonString(const String& value);

class Settings {
public:
    void begin();
    int get(Setting key) const;
    unsigned fullRefreshPages() const;
    unsigned layoutChanges() const { return layoutChanges_; }
    unsigned revision() const { return revision_; }
    bool set(const SettingSpec& spec, int value);
    String json() const;
    Preferences& storage() { return storage_; }

private:
    Preferences storage_;
    unsigned layoutChanges_ = 0;
    unsigned revision_ = 0;
    uint8_t values_[static_cast<unsigned>(Setting::Count)]{};
};
