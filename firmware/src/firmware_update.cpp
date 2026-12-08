#include "firmware_update.h"
#include "online_tls.h"
#include "version.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <ctime>

namespace {
constexpr auto ManifestUrl = "https://gitee.com/peng1719/jianshu-y1-updates/raw/master/update.json";

bool parseVersion(const char* source, uint32_t (&version)[3]) {
    if (*source == 'v') ++source;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned digits = 0;
        while (*source >= '0' && *source <= '9') {
            if (++digits > 6) return false;
            version[i] = version[i] * 10 + unsigned(*source++ - '0');
        }
        if (!digits) return false;
        if (i != 2 && *source++ != '.') return false;
    }
    return !*source;
}
}

void readFirmwareManifest(String& result, String& downloadUrl) {
    if (time(nullptr) < 1600000000) {
        configTime(0, 0, "ntp.aliyun.com", "pool.ntp.org");
        const uint32_t started = millis();
        while (time(nullptr) < 1600000000 && millis() - started < 10000) delay(200);
        if (time(nullptr) < 1600000000) {
            result = "时间未校准，请重试";
            return;
        }
    }
    result = "无法连接 Gitee";
    OnlineTlsClient client;
    client.setHandshakeTimeout(8);
    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(8000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(client, ManifestUrl)) return;
    http.addHeader("Accept", "application/json");
    http.addHeader("Cache-Control", "no-cache");
    const int status = http.GET();
    if (status <= 0) return;
    if (status != HTTP_CODE_OK) {
        result = "Gitee 返回错误 " + String(status);
        return;
    }
    JsonDocument manifest;
    const int length = http.getSize();
    if (length > 4096 || deserializeJson(manifest, http.getString())) {
        result = "无法读取 Gitee 更新清单";
        return;
    }
    const char* latest = manifest["firmwareVersion"] | "";
    uint32_t remote[3]{}, current[3]{};
    if (!parseVersion(latest, remote) || !parseVersion(Y1_FIRMWARE_VERSION, current)) {
        result = "更新清单中的固件版本无效";
        return;
    }
    int comparison = 0;
    for (unsigned i = 0; i < 3 && !comparison; ++i)
        comparison = remote[i] > current[i] ? 1 : remote[i] < current[i] ? -1 : 0;
    if (comparison > 0) {
        result = String("发现新版本 ") + latest;
        const String url = manifest["updateUrl"] | "";
        if (url.startsWith("https://") && url.length() <= 250) downloadUrl = url;
    } else if (comparison == 0) result = String("已是最新版本 ") + latest;
    else result = String("当前固件较新，Gitee 版本 ") + latest;
}
