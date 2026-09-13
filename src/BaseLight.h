#pragma once

//#include "common.h"
//#include "log.h"
#include "BaseItem.h"

#include "core/LightColour.h"
#include "core/StateSender.h"

#include <atomic>
#include <chrono>
#include <memory>

class BaseLight : virtual public BaseItem{
public:
    BaseLight(std::string const& ip, unsigned int startChannel  );
    virtual ~BaseLight();

    bool SendData( unsigned char *data) override;

    // Starts this light's sender. The plugin calls it once for each configured
    // light; a start channel of 0 leaves the light to commands only.
    void StartSequenceControl();
    // Tells the sender to stop without waiting for it.
    void RequestStopSequenceControl();
    // Stops the sender and waits for its thread. Safe to call more than once.
    // Every concrete light calls this first in its destructor, because the
    // sender thread calls into the derived object.
    void StopSequenceControl();

    virtual bool setLightOnRGB( uint8_t r, uint8_t g, uint8_t b, int color_Temp = 0, int period = 0) = 0;
    virtual bool setLightOnHSV( int hue, int saturation, int brightness, int color_Temp = 0, int period = 0) = 0;
    virtual bool setLightOff() = 0;

protected:
    uint8_t m_r;
    uint8_t m_g;
    uint8_t m_b;

    // How the sender sets the light for the sequence; runs only on the sender
    // thread. The default calls setLightOnRGB(). An override can give up early
    // once `stop` turns true.
    virtual bool sendLightColour(tplink::LightColour const& colour,
                                 std::atomic<bool> const& stop);

    void RGBtoHSIV(float fR, float fG, float fB, float& fH, float& fSI, float& fSV,float& fI, float& fV);
    void HSVtoRGB(float H, float S, float V, float& fR, float& fG, float& fB);

private:
    bool sendForSequence(tplink::LightColour const& colour,
                         std::atomic<bool> const& stop);
    void gaveUpForSequence(tplink::LightColour const& colour, unsigned tries,
                           std::chrono::milliseconds window);

    std::unique_ptr<tplink::StateSender<tplink::LightColour>> m_sender;
    unsigned m_failedTries = 0;  // sender thread only
};
