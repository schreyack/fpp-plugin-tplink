#include "BaseLight.h"

//#include "common.h"
#include "log.h"

#include <cmath>
#include <exception>
#include <string>

namespace {

// "2 min", "45 s" or "1500 ms", for the log.
std::string describeWindow(std::chrono::milliseconds window) {
    const long long ms = window.count();
    if (ms > 0 && ms % 60000 == 0) {
        return std::to_string(ms / 60000) + " min";
    }
    if (ms % 1000 == 0) {
        return std::to_string(ms / 1000) + " s";
    }
    return std::to_string(ms) + " ms";
}

}  // namespace

BaseLight::BaseLight(std::string const& ip, unsigned int startChannel) :
BaseItem(ip,startChannel),
    m_r(0),
    m_g(0),
    m_b(0)
{
}

BaseLight::~BaseLight() {
    StopSequenceControl();
}

// A light with a start channel follows three consecutive channels (R, G, B).
// When the colour changes, or after 1,201 unchanged frames, the newest colour
// is handed to the light's sender. The sender does all the network I/O on its
// own thread; SendData itself never blocks, spawns a thread or allocates.
bool BaseLight::SendData( unsigned char *data) {
    if(m_startChannel == 0){
        return false;
    }

    try
    {
        uint8_t r = data[m_startChannel - 1];
        uint8_t g = data[m_startChannel];
        uint8_t b = data[m_startChannel + 1];

        if(r == m_r && g == m_g && b == m_b) {
            if(m_seqCount < 1201) {
                ++ m_seqCount;
                return true;
            }
        }
        m_seqCount=0;
        m_r = r;
        m_g = g;
        m_b = b;

        if (m_sender) {
            m_sender->request(tplink::LightColour{r, g, b});
        } else {
            // No sender (start channel set after construction, or
            // StartSequenceControl not called): fall through without sending.
        }
        return true;
    }
    catch(std::exception const& ex)
    {
        LogInfo(VB_PLUGIN, "Error %s \n",ex.what());
    }
    return false;
}

void BaseLight::StartSequenceControl() {
    if (m_startChannel == 0 || m_sender) {
        return;
    }
    try {
        using Sender = tplink::StateSender<tplink::LightColour>;
        auto sender = std::make_unique<Sender>(
            [this](tplink::LightColour const& colour, std::atomic<bool> const& stop) {
                return sendForSequence(colour, stop);
            },
            Sender::defaultTiming(),
            [this](tplink::LightColour const& colour, unsigned tries,
                   std::chrono::milliseconds window) {
                gaveUpForSequence(colour, tries, window);
            });
        sender->start();
        m_sender = std::move(sender);
    } catch (std::exception const& ex) {
        LogInfo(VB_PLUGIN, "Could not start sequence control for %s: %s\n",
                m_ipAddress.c_str(), ex.what());
    }
}

void BaseLight::RequestStopSequenceControl() {
    if (m_sender) {
        m_sender->requestStop();
    }
}

void BaseLight::StopSequenceControl() {
    if (m_sender) {
        m_sender->stop();
    }
}

bool BaseLight::sendLightColour(tplink::LightColour const& colour,
                                std::atomic<bool> const&) {
    return setLightOnRGB(colour.r, colour.g, colour.b);
}

bool BaseLight::sendForSequence(tplink::LightColour const& colour,
                                std::atomic<bool> const& stop) {
    const bool ok = sendLightColour(colour, stop);
    if (ok) {
        if (m_failedTries > 0) {
            LogInfo(VB_PLUGIN, "Set %s to (%u,%u,%u) after %u failed tries\n",
                    m_ipAddress.c_str(), colour.r, colour.g, colour.b,
                    m_failedTries);
        }
        m_failedTries = 0;
    } else if (!stop.load()) {
        if (m_failedTries == 0) {
            LogInfo(VB_PLUGIN, "Could not set %s to (%u,%u,%u); retrying for up to %s\n",
                    m_ipAddress.c_str(), colour.r, colour.g, colour.b,
                    describeWindow(tplink::StateSender<tplink::LightColour>::defaultTiming().giveUpAfter).c_str());
        }
        ++m_failedTries;
    }
    return ok;
}

void BaseLight::gaveUpForSequence(tplink::LightColour const& colour,
                                  unsigned tries,
                                  std::chrono::milliseconds window) {
    LogInfo(VB_PLUGIN, "Gave up setting %s to (%u,%u,%u) after %u tries over %s; "
            "the next change on its channels will try again\n",
            m_ipAddress.c_str(), colour.r, colour.g, colour.b, tries,
            describeWindow(window).c_str());
    m_failedTries = 0;
}

void BaseLight::RGBtoHSIV(float fR, float fG, float fB, float& fH, float& fSI, float& fSV,float& fI, float& fV) {
    float M  = std::max(std::max(fR, fG), fB);
    float m = std::min(std::min(fR, fG), fB);
    float c = M-m;
    fV = M;
    //fL = (1.0/2.0)*(M+m);
    fI = (1.0/3.0)*(fR+fG+fB);

    if(c==0) {
        fH = 0.0;
        fSI = 0.0;
    }
    else {
        if(M==fR) {
            fH = fmod(((fG-fB)/c), 6.0);
        }
        else if(M==fG) {
            fH = (fB-fR)/c + 2.0;
        }
        else if(M==fB) {
            fH = (fR-fG)/c + 4.0;
        }
        fH *=60.0;
        if(fI!=0) {
            fSI = 1.0 - (m/fI);
        }
        else {
            fSI = 0.0;
        }
    }

    fSV = M == 0 ? 0 : (M - m) / M;

    if(fH < 0.0){
        fH += 360.0;
    }
}

void BaseLight::HSVtoRGB(float H, float S, float V, float& fR, float& fG, float& fB) {
    float r, g, b;
    float h = H / 360.0f;
    float s = S / 100.0f;
    float v = V / 100.0f;

    int i = floor(h * 6);
    float f = h * 6 - i;
    float p = v * (1 - s);
    float q = v * (1 - f * s);
    float t = v * (1 - (1 - f) * s);

    switch (i % 6) {
        case 0: r = v, g = t, b = p; break;
        case 1: r = q, g = v, b = p; break;
        case 2: r = p, g = v, b = t; break;
        case 3: r = p, g = q, b = v; break;
        case 4: r = t, g = p, b = v; break;
        case 5: r = v, g = p, b = q; break;
    }

    fR = r * 255;
    fG = g * 255;
    fB = b * 255;
}
