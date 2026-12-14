#include "settings.h"
#include "reading_mode.h"

const char* const settingsGroups[] = {"阅读", "墨水屏", "休眠与电源", "连接", "录音机", "关于", "反馈与支持"};
const size_t settingsGroupCount = sizeof(settingsGroups) / sizeof(settingsGroups[0]);

const SettingSpec settingsSpec[] = {
    {Setting::Size, "size", "阅读", "字号", {"20", "24", "28", "32", "36", "40", "44", "48"}, 8, 1},
    {Setting::Line, "line", "阅读", "行距", {"紧凑", "标准", "宽松"}, 3, 1},
    {Setting::Paragraph, "paragraph", "阅读", "段距", {"无", "标准", "宽松"}, 3, 1},
    {Setting::Margin, "margin", "阅读", "页边距", {"窄", "标准", "宽"}, 3, 1},
    {Setting::Indent, "indent", "阅读", "首行缩进", {"关闭", "开启"}, 2, 1},
    {Setting::Alignment, "alignment", "阅读", "段落对齐", {"左对齐", "居中"}, 2, 0},
    {Setting::Orientation, "orientation", "阅读", "屏幕方向", {"竖屏", "左横屏", "倒置", "右横屏"}, 4, 0},
    {Setting::Invert, "invert", "阅读", "黑底白字", {"关闭", "开启"}, 2, 0},
    {Setting::Weight, "weight", "阅读", "字形", {"标准", "加粗"}, 2, 0},
    {Setting::Progress, "progress", "阅读", "阅读进度", {"隐藏", "显示"}, 2, 1},
    {Setting::Hints, "hints", "阅读", "底部按键提示", {"隐藏", "显示"}, 2, 1},
    {Setting::FrontFlip, "frontFlip", "阅读", "正面翻页方向", {"右键向后", "右键向前"}, 2, 0},
    {Setting::SideFlip, "sideFlip", "阅读", "侧面翻页方向", {"上键向前", "上键向后"}, 2, 0},
    {Setting::FontScope, "fontScope", "阅读", "自定义字体范围", {"仅用于阅读", "全局使用"}, 2, 0},
    {Setting::Picture, "picture", "墨水屏", "书籍图片显示", {"灰度", "黑白抖动", "不显示"}, 3, 0},
    {Setting::SystemPicture, "systemPicture", "墨水屏", "系统图片显示", {"灰度", "黑白抖动"}, 2, 0},
    {Setting::Sleep, "sleep", "休眠与电源", "自动休眠", {"1 分钟", "3 分钟", "5 分钟", "10 分钟", "关闭"}, 5, 2},
    {Setting::Lock, "lock", "休眠与电源", "锁屏模式", {"图片", "待办", "消息", "融合"}, 4, 0},
    {Setting::BleWindow, "bleWindow", "连接", "手机蓝牙窗口", {"1 分钟", "3 分钟", "5 分钟"}, 3, 1},
    {Setting::Remote, "remote", "连接", "蓝牙遥控翻页", {"关闭", "开启"}, 2, 0},
    {Setting::ImmersiveLock, "immersiveLock", "休眠与电源", "沉浸式锁屏", {"关闭", "开启"}, 2, 0},
    {Setting::Microphone, "microphone", "录音机", "PDM 麦克风（已安装时启用）", {"关闭", "开启"}, 2, 0},
    {Setting::MicChannel, "micChannel", "录音机", "麦克风声道", {"左", "右"}, 2, 0},
    {Setting::HomeSpace, "homeSpace", "阅读", "首页默认阅读模式",
        {ReadingModeNames[0], ReadingModeNames[1], ReadingModeNames[2]}, 3, 0},
    {Setting::FullRefresh, "fullRefresh", "墨水屏", "阅读全刷间隔", {"1 页", "5 页", "10 页", "20 页", "30 页", "50 页"}, 6, 3},
    {Setting::Sunlight, "sunlight", "墨水屏", "抗强光模式", {"关闭", "开启"}, 2, 0},
};
const size_t settingsCount = sizeof(settingsSpec) / sizeof(settingsSpec[0]);

String jsonString(const String& value) {
    String result = "\"";
    result.reserve(value.length() + 2);
    for (char ch : value) {
        switch (ch) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (static_cast<uint8_t>(ch) >= 0x20) result += ch;
        }
    }
    result += '"';
    return result;
}

void Settings::begin() {
    storage_.begin("y1reader");
    for (const auto& spec : settingsSpec) {
        const uint8_t value = storage_.getUChar(spec.id, spec.initial);
        values_[static_cast<unsigned>(spec.key)] = value < spec.count ? value : spec.initial;
    }
}

int Settings::get(Setting key) const { return values_[static_cast<unsigned>(key)]; }

unsigned Settings::fullRefreshPages() const {
    const auto& spec = settingsSpec[static_cast<unsigned>(Setting::FullRefresh)];
    return atoi(spec.options[get(Setting::FullRefresh)]);
}

bool Settings::set(const SettingSpec& spec, int value) {
    if (value < 0 || value >= spec.count) return false;
    auto& current = values_[static_cast<unsigned>(spec.key)];
    if (value == current) return true;
    if (storage_.putUChar(spec.id, value) != 1) return false;
    current = value;
    ++revision_;
    switch (spec.key) {
        case Setting::Size: case Setting::Line: case Setting::Paragraph: case Setting::Margin:
        case Setting::Indent: case Setting::Orientation: case Setting::Progress: case Setting::Hints:
        case Setting::Picture:
            ++layoutChanges_;
            break;
        default: break;
    }
    return true;
}

String Settings::json() const {
    String result = "[";
    for (const auto& spec : settingsSpec) {
        if (result.length() > 1) result += ',';
        result += "{\"id\":" + jsonString(spec.id) + ",\"group\":" + jsonString(spec.group);
        result += ",\"label\":" + jsonString(spec.label) + ",\"value\":" + String(get(spec.key));
        result += ",\"options\":[";
        for (unsigned index = 0; index < spec.count; ++index) {
            if (index) result += ',';
            // Remote selectors save immediately, so show the warning before selection.
            if (spec.key == Setting::Sunlight)
                result += jsonString(index ? "开启（可能发灰或出现残影）" : "关闭（分场景刷新）");
            else result += jsonString(spec.options[index]);
        }
        result += "]}";
    }
    return result + ']';
}
