#include <cassert>
#include <iostream>
#include <string>
#include "call_ui.h"

int main() {
    assert(callui::route(false, false, 100).find(L"not sending") != std::wstring::npos);
    assert(callui::route(true, false, 100).find(L"Starting") != std::wstring::npos);
    assert(callui::route(true, true, 0).find(L"Raw") != std::wstring::npos);
    assert(callui::route(true, true, 65).find(L"65%") != std::wstring::npos);
    callui::Levels mic;
    mic.sample(0.1f, 100);
    assert(mic.db == -20 && mic.hint(100).empty());
    mic.sample(1.f, 200);
    mic.sample(0.f, 300);
    assert(mic.hint(300).find(L"gain") != std::wstring::npos);
    assert(mic.hint(2500).empty());
    assert(mic.hint(5500).find(L"mute") != std::wstring::npos);
    mic.sample(0.01f, 5600);
    assert(mic.hint(5600).empty() && mic.db == -40);
    using callui::Cable;
    assert(callui::advice(Cable::Missing).find(L"enable") != std::wstring::npos);
    assert(callui::advice(Cable::Muted).find(L"Unmute") != std::wstring::npos);
    assert(callui::advice(Cable::Zero).find(L"Raise") != std::wstring::npos);
    assert(callui::advice(Cable::Unknown).find(L"verify") != std::wstring::npos);
    assert(callui::advice(Cable::Available).find(L"Mic Test") != std::wstring::npos);
    std::cout << "Call UI tests passed\n";
}
