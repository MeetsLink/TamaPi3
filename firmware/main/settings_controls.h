#pragma once
#include <stdint.h>

struct SettingsInput {
  uint8_t gameButtons = 0;
  int8_t volumeDelta = 0;
  bool opened = false, saveRequested = false;
};

// Frontend input arbitration; contains no emulator or hardware dependencies.
class SettingsControls {
public:
  static constexpr uint32_t HoldMs = 1200;
  bool isOpen() const { return open; }
  static uint32_t adjustedVolume(uint32_t current, int delta) {
    int value = (int)current + delta;
    return value < 0 ? 0u : value > 100 ? 100u : (uint32_t)value;
  }
  void closeConfirmed() {
    open = false; releaseGate = true; menuWaitRelease = true;
    chord = shortChord = false; pulses = previous = 0;
  }
  SettingsInput update(uint8_t raw, uint32_t now) {
    raw &= 7;
    SettingsInput out;
    if (open) {
      if (menuWaitRelease) {
        if (!raw) { menuWaitRelease = false; previous = 0; repeatButton = 0; }
        return out;
      }
      uint8_t down = raw & (uint8_t)~previous;
      previous = raw;
      if (raw & 4) { out.saveRequested = (down & 4)!=0; repeatButton = 0; return out; }
      uint8_t adjust = (raw & 3)==1 ? 1 : (raw & 3)==2 ? 2 : 0;
      if (!adjust) { repeatButton = 0; return out; }
      if (adjust != repeatButton) {
        repeatButton = adjust; repeatAt = now; repeated = false;
        out.volumeDelta = adjust==1 ? -5 : 5;
      } else if (now-repeatAt >= (repeated ? 120u : 500u)) {
        repeatAt = now; repeated = true; out.volumeDelta = adjust==1 ? -5 : 5;
      }
      return out;
    }
    if (releaseGate) {
      if (!raw) { releaseGate = false; previous = 0; }
      return out;
    }
    if (chord) {
      previous = raw;
      if (raw==3) {
        if (now-chordAt >= HoldMs) {
          open = true; chord = false; menuWaitRelease = true;
          out.opened = true;
        }
        return out;
      }
      chord = false; shortChord = true;
    }
    if (shortChord) {
      // Preserve a short A+B combo, but never replay the reserved long hold.
      out.gameButtons = raw & 4;
      previous = raw;
      if (!(raw & 3)) {
        shortChord = false; pulses = 3; pulseAt = now; previous = raw;
        out.gameButtons |= 3;
      }
      return out;
    }
    if (raw==3) {
      chord = true; chordAt = now; pulses = 0; previous = raw;
      delivered[0] = delivered[1] = false;
      return out;
    }
    if (pulses && now-pulseAt >= 40) pulses = 0;
    uint8_t down = raw & (uint8_t)~previous;
    uint8_t up = previous & (uint8_t)~raw;
    out.gameButtons = raw & 4;
    for (unsigned i=0; i<2; ++i) {
      uint8_t bit = 1u << i;
      if (down & bit) { downAt[i] = now; delivered[i] = false; }
      if ((up & bit) && !delivered[i]) { pulses |= bit; pulseAt = now; }
      // A short grace period allows near-simultaneous A+B to be captured.
      // C combinations stay immediate; brief single taps are replayed once.
      if ((raw & bit) && ((raw & 4) || now-downAt[i]>=40)) {
        out.gameButtons |= bit; delivered[i] = true;
      }
    }
    out.gameButtons |= pulses;
    previous = raw;
    return out;
  }
private:
  bool open = false, releaseGate = false, chord = false, shortChord = false;
  bool menuWaitRelease = true, repeated = false, delivered[2]{};
  uint8_t previous = 0, pulses = 0, repeatButton = 0;
  uint32_t chordAt = 0, pulseAt = 0, repeatAt = 0, downAt[2]{};
};
