#include "y1_board.h"

#include <driver/adc.h>
#include <esp_adc_cal.h>
#include <soc/adc_channel.h>

bool y1hw::readUsbSenseMillivolts(unsigned& millivolts) {
    static_assert(UsbSenseAdc == 11, "Check the ADC2 channel for USB sense");
    constexpr auto Channel = ADC2_GPIO11_CHANNEL;
    constexpr auto Width = ADC_WIDTH_BIT_12;
    constexpr auto Attenuation = ADC_ATTEN_DB_12;
    static esp_adc_cal_characteristics_t calibration{};
    static bool initialized = false;
    if (!initialized) {
        if (adc2_config_channel_atten(Channel, Attenuation) != ESP_OK) return false;
        esp_adc_cal_characterize(ADC_UNIT_2, Attenuation, Width, 1100, &calibration);
        initialized = true;
    }
    int raw;
    // Let the ADC2 arbiter prioritize the radio. A failed read is not a 0 V sample.
    if (adc2_get_raw(Channel, Width, &raw) != ESP_OK) return false;
    millivolts = esp_adc_cal_raw_to_voltage(raw, &calibration);
    return true;
}
