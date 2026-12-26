#pragma once
#include <algorithm>
#include <cstdint>

// Host detection is based on USB SOF packets, not a VBUS pin. With a wall
// charger, STAT can prove charging, but its high level alone proves nothing.
struct BatteryMeter {
    enum class Mode : uint8_t { Battery, Usb, Charging, Full };
    static const char *name(Mode mode) {
        switch (mode) {
        case Mode::Charging: return "charging";
        case Mode::Full: return "full";
        case Mode::Usb: return "usb";
        default: return "battery";
        }
    }
    static int percent(int mv) {
        if (mv<2500 || mv>4350) return -1;
        constexpr int levels[]={3300,3600,3690,3740,3780,3820,3870,3930,4000,4090,4200};
        if (mv<=levels[0]) return 0;
        for (int i=1;i<=10;++i) {
            if (mv>levels[i]) continue;
            int step=levels[i]-levels[i-1];
            return 10*(i-1)+((mv-levels[i-1])*10+step/2)/step;
        }
        return 100;
    }

    struct Reading {
        uint32_t seconds;
        int16_t rawMv, mv;
        int8_t estimate, display;
        Mode mode;
        bool host;
    };
    Reading value{0,0,0,-1,-1,Mode::Battery,false};

    void sample(int64_t now, int raw, bool charging, bool host) {
        const bool stale=last<0 || now-last>15000000;
        last=now;
        const int rawPercent=percent(raw);
        const bool valid=rawPercent>=0;
        const bool continuous=valid && !stale && value.estimate>=0;
        const int mv=continuous && rawPercent>15 ? (3*value.mv+raw+2)/4 : raw;
        const int estimate=percent(mv);
        Mode mode=charging ? Mode::Charging : host ? Mode::Usb : Mode::Battery;

        // Arm only after sustained near-CV charging with a host present. Confirm
        // termination after at least four seconds of inactive STAT.
        if (!host || !continuous) {
            nearSince=doneSince=fullSince=-1;
            settled=0;
        }
        if (charging) {
            if (doneSince>=0) nearSince=-1;
            doneSince=fullSince=-1;
            settled=0;
            if (!host || !valid || raw<4140) nearSince=-1;
            else if (nearSince<0) nearSince=now;
        } else if (nearSince>=0) {
            if (doneSince<0) {
                if (lastCharging-nearSince>=4000000 && raw>=4110) doneSince=now;
                else nearSince=-1;
            }
            if (raw<4090) nearSince=doneSince=-1;
            if (doneSince>=0 && now-doneSince>=4000000) {
                fullSince=now;
                nearSince=doneSince=-1;
            }
        }
        if (charging) lastCharging=now;
        if (fullSince>=0) {
            // Normal voltage relaxation after termination is not a discharge.
            // Release on a sustained drop or an abrupt low reading, even on USB.
            if (!settled && now-fullSince>=120000000) settled=mv;
            if (raw<4000 || mv<4090 || (settled && mv<settled-45)) {
                fullSince=-1;
                settled=0;
            } else mode=Mode::Full;
        }
        int display=estimate;
        if (mode==Mode::Full) display=100;
        else if (charging && valid) display=std::min(99,estimate);
        // On unplug, converge to the voltage estimate, without delaying a low
        // battery warning or carrying a stale value across a standby gap.
        if (continuous && mode==Mode::Battery && value.mode==Mode::Full) easing=true;
        if (!continuous || mode!=Mode::Battery || estimate<=15 || estimate>=value.display) easing=false;
        if (easing) display=std::max(estimate,int(value.display)-1);
        value={uint32_t(now/1000000),int16_t(raw),int16_t(mv),int8_t(estimate),int8_t(display),mode,host};
    }
    bool smoothing() const { return easing; }
private:
    int64_t last=-1, lastCharging=-1, nearSince=-1, doneSince=-1, fullSince=-1;
    int settled=0;
    bool easing=false;
};

// RAM-only history. The input task never wakes a sleeping board or writes to SD.
struct BatteryHistory {
    static constexpr unsigned Capacity=512;
    BatteryMeter::Reading readings[Capacity];
    unsigned count, next;
    void append(const BatteryMeter::Reading &sample) {
        if (count) {
            const auto &prev=readings[(next+Capacity-1)%Capacity];
            if (sample.seconds-prev.seconds<300 && sample.mode==prev.mode &&
                sample.host==prev.host && (sample.estimate<0)==(prev.estimate<0)) return;
        }
        readings[next]=sample;
        next=(next+1)%Capacity;
        if (count<Capacity) ++count;
    }
    const BatteryMeter::Reading &at(unsigned i) const {
        return readings[(next+Capacity-count+i)%Capacity];
    }
};
