#include "../controller/continuity.h"
#include <cassert>
#include <cmath>
int main() {
    cm2::Continuity c;
    float frame[512], pad[128];
    c.silence(pad, 128);
    for (float x : pad) assert(x == 0);
    for (auto& x : frame) x = .8f;
    c.audio(frame, 512);
    c.silence(pad, 128);
    assert(std::abs(pad[0]-.8f)<.01 && pad[127]==0);
    for (int i=1;i<128;i++) assert(pad[i]<=pad[i-1]);
    c.silence(pad, 128);
    for (auto x : pad) assert(x == 0);
    for (auto& x : frame) x = -.9f;
    c.audio(frame, 512);
    assert(std::abs(frame[0])<.01 && frame[127]==-.9f);
    c.discontinuity();
    for (auto& x : frame) x = .9f;
    c.audio(frame, 512);
    assert(std::abs(frame[0]+.9f)<.02 && frame[127]==.9f);
    for (auto& x : frame) x = .5f;
    c.audio(frame, 512);
    for (auto x : frame) assert(x == .5f);
}
