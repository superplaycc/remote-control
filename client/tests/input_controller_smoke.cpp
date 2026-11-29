// Compile this test alone: the implementation is included with only SendInput
// substituted. No keyboard or mouse events reach the interactive desktop.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <cstdio>
#include <vector>
static bool acceptInput = true;
static std::vector<INPUT> submitted;
static UINT WINAPI TestSendInput(UINT count, LPINPUT inputs, int size) {
    if (size != sizeof(INPUT)) return 0;
    submitted.insert(submitted.end(), inputs, inputs + count);
    return acceptInput ? count : 0;
}
#define SendInput TestSendInput
#include "../src/session_io.cpp"
#undef SendInput

int main() {
    int checks = 0;
    const auto check = [&](bool result, const char* name) {
        ++checks;
        if (!result) { std::fprintf(stderr, "FAIL: %s\n", name); std::exit(1); }
    };
    remote::InputController disabled(false);
    check(!disabled.apply({{"type","input"},{"kind","key"},{"vk",65},{"down",true}}) && submitted.empty(), "disabled control");
    remote::InputController controller(true);
    check(!controller.apply({{"type","input"},{"kind","wheel"},{"delta",UINT64_MAX}}) && submitted.empty(), "unsigned overflow rejected");
    check(!controller.apply({{"type","input"},{"kind","move"},{"x",1.1},{"y",0.5}}) && submitted.empty(), "coordinates validated");
    check(controller.apply({{"type","input"},{"kind","move"},{"x",0.0},{"y",1.0}}), "move accepted");
    check(submitted.back().mi.dx == 0 && submitted.back().mi.dy == 65535 &&
          (submitted.back().mi.dwFlags & MOUSEEVENTF_ABSOLUTE) &&
          !(submitted.back().mi.dwFlags & MOUSEEVENTF_VIRTUALDESK), "primary display endpoints");
    submitted.clear();
    acceptInput = false;
    check(!controller.apply({{"type","input"},{"kind","key"},{"vk",65},{"down",true}}), "keydown failure reported");
    controller.releaseAll();
    check(submitted.size() == 1, "failed keydown not tracked");
    submitted.clear();
    acceptInput = true;
    check(controller.apply({{"type","input"},{"kind","key"},{"vk",VK_RCONTROL},{"down",true}}), "keydown tracked");
    check((submitted.back().ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0, "extended control flag");
    check(controller.apply({{"type","input"},{"kind","button"},{"button","left"},{"down",true}}), "mouse down tracked");
    acceptInput = false;
    controller.releaseAll();
    check(submitted.size() == 4 && (submitted[2].ki.dwFlags & KEYEVENTF_KEYUP) &&
          submitted[3].mi.dwFlags == MOUSEEVENTF_LEFTUP, "release failures reported by API");
    acceptInput = true;
    controller.releaseAll();
    check(submitted.size() == 6 && (submitted[4].ki.dwFlags & KEYEVENTF_KEYUP) &&
          submitted[5].mi.dwFlags == MOUSEEVENTF_LEFTUP, "failed releases retried");
    controller.releaseAll();
    check(submitted.size() == 6, "successful releases removed");
    check(controller.apply({{"type","input"},{"kind","release_all"}}), "release message accepted");
    check(!controller.apply({{"type","input"},{"kind","key"},{"vk",VK_PACKET},{"down",true}}), "unsupported unicode packets rejected");
    std::printf("PASS: %d input checks; SendInput substituted, no desktop injection\n", checks);
}
